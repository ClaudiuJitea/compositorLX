#include "io/MovieExporter.h"

#include "core/EditorSession.h"
#include "io/MovieDecoder.h"
#include "rendering/DeepImage.h"
#include "rendering/LayerRenderer.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QPainter>
#include <QTemporaryDir>
#include <QThread>
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <future>
#include <memory>
#include <optional>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

namespace compositor::MovieExporter {
namespace {
QString words(const char *text) { return QCoreApplication::translate("MovieExporter", text); }
QString averror(int code)
{
    char text[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(code, text, sizeof text);
    return QString::fromUtf8(text);
}

struct Freed {
    void operator()(AVCodecContext *p) const { avcodec_free_context(&p); }
    void operator()(AVFrame *p) const { av_frame_free(&p); }
    void operator()(AVPacket *p) const { av_packet_free(&p); }
    void operator()(SwsContext *p) const { sws_freeContext(p); }
    void operator()(AVDictionary *p) const { av_dict_free(&p); }
};
using Codec = std::unique_ptr<AVCodecContext, Freed>;
using Frame = std::unique_ptr<AVFrame, Freed>;
using Packet = std::unique_ptr<AVPacket, Freed>;
struct Input {
    AVFormatContext *format = nullptr;
    ~Input() { avformat_close_input(&format); }
};
struct Output {
    AVFormatContext *format = nullptr;
    ~Output() { if (format) { avio_closep(&format->pb); avformat_free_context(format); } }
};

// H.264 plays everywhere; HEVC takes over above 4K, as on macOS.
bool isLarge(const QSize &size) { return std::max(size.width(), size.height()) > 3840 || qint64(size.width()) * size.height() > 9'000'000; }

const AVCodec *videoEncoder(bool large)
{
    const QVector<const char *> names = large ? QVector<const char *>{"libx265", "libx264", "libopenh264", "mpeg4"}
                                              : QVector<const char *>{"libx264", "libopenh264", "libx265", "mpeg4"};
    for (const char *name : names) if (const AVCodec *codec = avcodec_find_encoder_by_name(name)) return codec;
    return nullptr;
}

// Bits a second for busy footage at High. The encoder works to a quality and only stops here, so plain footage takes less.
double bitRate(const QSize &size, double frameRate, bool hevc)
{
    return std::max(300'000.0, (hevc ? .13 : .2) * size.width() * size.height() * std::clamp(frameRate, 1.0, 120.0));
}

struct Playing {
    QUuid id;
    QString name, path;
    std::unique_ptr<MovieDecoder> decoder;
    QImage shown;
};

std::vector<Playing> openMovies(const Document &document, QString *error)
{
    std::vector<Playing> movies;
    for (const Layer &layer : movieLayers(document)) {
        const QString path = EditorSession::moviePath(*layer.movie);
        std::unique_ptr<MovieDecoder> decoder = path.isEmpty() || !QFileInfo(path).isFile() ? nullptr : MovieDecoder::open(path);
        if (!decoder) {
            if (error) *error = words("The movie for “%1” can’t be found. Right-click its timeline to relink it, then export again.").arg(layer.name);
            return {};
        }
        movies.push_back({layer.id, layer.name, path, std::move(decoder), {}});
    }
    if (movies.empty() && error) *error = words("The document has no visible movie layer.");
    return movies;
}

size_t longest(const std::vector<Playing> &movies)
{
    size_t at = 0;
    for (size_t i = 1; i < movies.size(); ++i) if (movies[i].decoder->info().duration > movies[at].decoder->info().duration) at = i;
    return at;
}

// The document with its movies' frames in, flattened as a still export of it is, over the background.
QImage drawn(const Document &document, const QHash<QUuid, QImage> &frames, const QSize &size, const QColor &background)
{
    Document shown = document;
    for (Layer &layer : shown.layers) if (const auto frame = frames.constFind(layer.id); frame != frames.cend()) layer.image = *frame;
    QImage flat = DeepImage::dithered(LayerRenderer::flattened(shown));
    if (flat.isNull()) return {};
    if (flat.size() != size) flat = flat.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    QImage result(size, QImage::Format_RGBX8888);
    if (result.isNull()) return {};
    result.fill(background);
    QPainter painter(&result);
    painter.drawImage(0, 0, flat);
    painter.end();
    return result;
}

// The longest movie's sound: copied as it is where a MOV can hold it, which is nearly always as it came from one;
// anything else (Opus, FLAC) becomes AAC.
class Sound {
public:
    bool open(const QString &path, double start, AVFormatContext *output, QString *error)
    {
        start_ = start;
        const QByteArray file = QFile::encodeName(path);
        if (avformat_open_input(&input_.format, file.constData(), nullptr, nullptr) < 0 || avformat_find_stream_info(input_.format, nullptr) < 0) return true;
        const AVCodec *codec = nullptr;
        index_ = av_find_best_stream(input_.format, AVMEDIA_TYPE_AUDIO, -1, -1, &codec, 0);
        if (index_ < 0) return true;
        for (unsigned i = 0; i < input_.format->nb_streams; ++i) if (int(i) != index_) input_.format->streams[i]->discard = AVDISCARD_ALL;
        const AVStream *from = input_.format->streams[index_];
        stream_ = avformat_new_stream(output, nullptr);
        packet_.reset(av_packet_alloc());
        if (!stream_ || !packet_) return fail(error, AVERROR(ENOMEM));
        if (avformat_query_codec(output->oformat, from->codecpar->codec_id, FF_COMPLIANCE_NORMAL) == 1) {
            if (const int status = avcodec_parameters_copy(stream_->codecpar, from->codecpar); status < 0) return fail(error, status);
            stream_->codecpar->codec_tag = 0;
            stream_->time_base = from->time_base;
            return true;
        }
        return openEncoder(codec, from, output, error);
    }
    [[nodiscard]] bool present() const { return stream_ != nullptr; }

    // Writes the sound up to `seconds`, or all that's left.
    bool write(AVFormatContext *output, double seconds, QString *error)
    {
        while (stream_ && !ended_ && written_ < seconds) {
            const int status = av_read_frame(input_.format, packet_.get());
            if (status < 0) {
                ended_ = true;
                if (status != AVERROR_EOF) return fail(error, status);
                if (decoder_ && (!decode(nullptr, output, error) || !encode(true, output, error))) return false;
                break;
            }
            if (packet_->stream_index != index_) { av_packet_unref(packet_.get()); continue; }
            const AVRational base = input_.format->streams[index_]->time_base;
            const int64_t offset = std::llround(start_ / av_q2d(base));
            if (packet_->pts != AV_NOPTS_VALUE) packet_->pts -= offset;
            if (packet_->dts != AV_NOPTS_VALUE) packet_->dts -= offset;
            if (packet_->dts != AV_NOPTS_VALUE) written_ = double(packet_->dts) * av_q2d(base);
            if (decoder_) {
                const bool done = decode(packet_.get(), output, error);
                av_packet_unref(packet_.get());
                if (!done) return false;
                continue;
            }
            av_packet_rescale_ts(packet_.get(), base, stream_->time_base);
            packet_->stream_index = stream_->index;
            packet_->pos = -1;
            if (const int put = av_interleaved_write_frame(output, packet_.get()); put < 0) return fail(error, put);
        }
        return true;
    }

private:
    static bool fail(QString *error, int status)
    {
        if (error) *error = words("The movie’s sound could not be written (%1).").arg(averror(status));
        return false;
    }

    bool openEncoder(const AVCodec *codec, const AVStream *from, AVFormatContext *output, QString *error)
    {
        const AVCodec *aac = avcodec_find_encoder(AV_CODEC_ID_AAC);
        decoder_.reset(codec ? avcodec_alloc_context3(codec) : nullptr);
        encoder_.reset(aac ? avcodec_alloc_context3(aac) : nullptr);
        decoded_.reset(av_frame_alloc());
        if (!decoder_ || !encoder_ || !decoded_) return fail(error, AVERROR_ENCODER_NOT_FOUND);
        int status = avcodec_parameters_to_context(decoder_.get(), from->codecpar);
        decoder_->pkt_timebase = from->time_base;
        if (status >= 0) status = avcodec_open2(decoder_.get(), codec, nullptr);
        if (status < 0) return fail(error, status);
        encoder_->sample_fmt = AV_SAMPLE_FMT_FLTP;
        encoder_->sample_rate = decoder_->sample_rate;
        encoder_->bit_rate = 96'000 * std::max(1, decoder_->ch_layout.nb_channels);
        encoder_->time_base = {1, decoder_->sample_rate};
        av_channel_layout_copy(&encoder_->ch_layout, &decoder_->ch_layout);
        if (encoder_->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC) av_channel_layout_default(&encoder_->ch_layout, decoder_->ch_layout.nb_channels);
        if (output->oformat->flags & AVFMT_GLOBALHEADER) encoder_->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        status = avcodec_open2(encoder_.get(), aac, nullptr);
        if (status >= 0) status = avcodec_parameters_from_context(stream_->codecpar, encoder_.get());
        if (status < 0) return fail(error, status);
        stream_->time_base = encoder_->time_base;
        samples_.resize(size_t(encoder_->ch_layout.nb_channels));
        return true;
    }

    bool decode(const AVPacket *packet, AVFormatContext *output, QString *error)
    {
        if (const int sent = avcodec_send_packet(decoder_.get(), packet); sent < 0 && sent != AVERROR_EOF && sent != AVERROR_INVALIDDATA) return fail(error, sent);
        for (;;) {
            const int received = avcodec_receive_frame(decoder_.get(), decoded_.get());
            if (received == AVERROR(EAGAIN) || received == AVERROR_EOF) return true;
            if (received < 0) return fail(error, received);
            if (!first_ && decoded_->best_effort_timestamp != AV_NOPTS_VALUE)
                first_ = av_rescale_q(decoded_->best_effort_timestamp, input_.format->streams[index_]->time_base, encoder_->time_base);
            for (size_t c = 0; c < samples_.size(); ++c) append(int(c));
            av_frame_unref(decoded_.get());
            if (!encode(false, output, error)) return false;
        }
    }

    // One channel's samples as floats, from whichever way the decoder gives them.
    void append(int channel)
    {
        const auto format = AVSampleFormat(decoded_->format);
        const bool planar = av_sample_fmt_is_planar(format);
        const int channels = decoded_->ch_layout.nb_channels, from = std::min(channel, channels - 1);
        const uint8_t *data = planar ? decoded_->extended_data[from] : decoded_->extended_data[0];
        std::vector<float> &out = samples_[size_t(channel)];
        for (int i = 0; i < decoded_->nb_samples; ++i) {
            const int at = planar ? i : i * channels + from;
            switch (av_get_packed_sample_fmt(format)) {
            case AV_SAMPLE_FMT_U8: out.push_back((float(data[at]) - 128) / 128); break;
            case AV_SAMPLE_FMT_S16: out.push_back(float(reinterpret_cast<const int16_t *>(data)[at]) / 32768); break;
            case AV_SAMPLE_FMT_S32: out.push_back(float(double(reinterpret_cast<const int32_t *>(data)[at]) / 2147483648.0)); break;
            case AV_SAMPLE_FMT_DBL: out.push_back(float(reinterpret_cast<const double *>(data)[at])); break;
            case AV_SAMPLE_FMT_FLT: out.push_back(reinterpret_cast<const float *>(data)[at]); break;
            default: out.push_back(0); break;
            }
        }
    }

    bool encode(bool finish, AVFormatContext *output, QString *error)
    {
        const size_t size = size_t(encoder_->frame_size > 0 ? encoder_->frame_size : 1024);
        while (!samples_.empty() && (samples_[0].size() >= size || (finish && !samples_[0].empty()))) {
            const int count = int(std::min(size, samples_[0].size()));
            Frame frame(av_frame_alloc());
            frame->format = encoder_->sample_fmt;
            frame->nb_samples = count;
            frame->sample_rate = encoder_->sample_rate;
            av_channel_layout_copy(&frame->ch_layout, &encoder_->ch_layout);
            if (const int status = av_frame_get_buffer(frame.get(), 0); status < 0) return fail(error, status);
            for (size_t c = 0; c < samples_.size(); ++c) {
                std::copy_n(samples_[c].begin(), count, reinterpret_cast<float *>(frame->extended_data[c]));
                samples_[c].erase(samples_[c].begin(), samples_[c].begin() + count);
            }
            frame->pts = first_.value_or(0) + encoded_;
            encoded_ += count;
            if (!send(frame.get(), output, error)) return false;
        }
        return !finish || send(nullptr, output, error);
    }

    bool send(const AVFrame *frame, AVFormatContext *output, QString *error)
    {
        if (const int sent = avcodec_send_frame(encoder_.get(), frame); sent < 0) return fail(error, sent);
        Packet packet(av_packet_alloc());
        for (;;) {
            const int received = avcodec_receive_packet(encoder_.get(), packet.get());
            if (received == AVERROR(EAGAIN) || received == AVERROR_EOF) return true;
            if (received < 0) return fail(error, received);
            av_packet_rescale_ts(packet.get(), encoder_->time_base, stream_->time_base);
            packet->stream_index = stream_->index;
            if (const int put = av_interleaved_write_frame(output, packet.get()); put < 0) return fail(error, put);
        }
    }

    Input input_;
    AVStream *stream_ = nullptr;
    Codec decoder_, encoder_;
    Frame decoded_;
    Packet packet_;
    std::vector<std::vector<float>> samples_;
    std::optional<int64_t> first_;
    int64_t encoded_ = 0;
    int index_ = -1;
    double start_ = 0, written_ = -1e9;
    bool ended_ = false;
};

// The picture: H.264 or HEVC at the movie's own frame times, in standard-range Rec. 709.
class Picture {
public:
    bool open(const QSize &size, MovieQuality quality, double frameRate, AVFormatContext *output, QString *error)
    {
        const AVCodec *codec = videoEncoder(isLarge(size));
        encoder_.reset(codec ? avcodec_alloc_context3(codec) : nullptr);
        stream_ = avformat_new_stream(output, nullptr);
        if (!encoder_ || !stream_) return fail(error, AVERROR_ENCODER_NOT_FOUND);
        const QByteArray name = codec->name;
        const bool hevc = codec->id == AV_CODEC_ID_HEVC;
        encoder_->width = size.width();
        encoder_->height = size.height();
        encoder_->pix_fmt = AV_PIX_FMT_YUV420P;
        encoder_->time_base = timeBase;
        encoder_->framerate = av_d2q(frameRate > 0 ? frameRate : 30, 100'000);
        encoder_->color_primaries = AVCOL_PRI_BT709;
        encoder_->color_trc = AVCOL_TRC_BT709;
        encoder_->colorspace = AVCOL_SPC_BT709;
        encoder_->color_range = AVCOL_RANGE_MPEG;
        encoder_->gop_size = std::clamp(int(std::lround((frameRate > 0 ? frameRate : 30) * 2)), 1, 250);
        encoder_->thread_count = 0;
        if (output->oformat->flags & AVFMT_GLOBALHEADER) encoder_->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        if (hevc) encoder_->codec_tag = MKTAG('h', 'v', 'c', '1');   // the one QuickTime plays
        const double rate = bitRate(size, frameRate, hevc) * share(quality);
        AVDictionary *made = nullptr;
        if (name == "libx264" || name == "libx265") {
            // To a quality, six steps taking about half the room, and never past the rate the estimate is made from.
            const int steps = quality == MovieQuality::High ? 0 : quality == MovieQuality::Medium ? 6 : 12;
            av_dict_set_int(&made, "crf", (hevc ? 20 : 18) + steps, 0);
            encoder_->rc_max_rate = std::llround(rate);
            encoder_->rc_buffer_size = int(std::min(rate * 2, 2e9));
            av_dict_set(&made, "preset", "fast", 0);
            if (hevc) av_dict_set(&made, "x265-params", isLarge(size) ? "log-level=error:rc-lookahead=10:frame-threads=2" : "log-level=error", 0);
        } else {
            encoder_->bit_rate = std::llround(rate);
        }
        int status = avcodec_open2(encoder_.get(), codec, &made);
        av_dict_free(&made);
        if (status >= 0) status = avcodec_parameters_from_context(stream_->codecpar, encoder_.get());
        if (status < 0) return fail(error, status);
        stream_->time_base = encoder_->time_base;
        stream_->avg_frame_rate = encoder_->framerate;
        sws_.reset(sws_getContext(size.width(), size.height(), AV_PIX_FMT_RGB0, size.width(), size.height(), AV_PIX_FMT_YUV420P,
                                  SWS_BICUBIC | SWS_ACCURATE_RND | SWS_FULL_CHR_H_INP, nullptr, nullptr, nullptr));
        if (!sws_) return fail(error, AVERROR(ENOMEM));
        const int *matrix = sws_getCoefficients(SWS_CS_ITU709);
        sws_setColorspaceDetails(sws_.get(), matrix, 1, matrix, 0, 0, 1 << 16, 1 << 16);
        return true;
    }

    bool write(const QImage &image, double start, double duration, AVFormatContext *output, QString *error)
    {
        Frame frame(av_frame_alloc());
        frame->format = encoder_->pix_fmt;
        frame->width = encoder_->width;
        frame->height = encoder_->height;
        if (const int status = av_frame_get_buffer(frame.get(), 0); status < 0) return fail(error, status);
        const uint8_t *planes[4] = {image.constBits(), nullptr, nullptr, nullptr};
        const int strides[4] = {int(image.bytesPerLine()), 0, 0, 0};
        sws_scale(sws_.get(), planes, strides, 0, image.height(), frame->data, frame->linesize);
        frame->color_primaries = encoder_->color_primaries;
        frame->color_trc = encoder_->color_trc;
        frame->colorspace = encoder_->colorspace;
        frame->color_range = encoder_->color_range;
        frame->pts = std::max(last_ + 1, int64_t(std::llround(start / av_q2d(timeBase))));
        last_ = frame->pts;
        durations_.insert(frame->pts, std::max<int64_t>(1, std::llround(duration / av_q2d(timeBase))));
        return send(frame.get(), output, error);
    }
    bool finish(AVFormatContext *output, QString *error) { return send(nullptr, output, error); }

private:
    // QuickTime's own video timescale holds every usual frame rate's times whole, 23.976 and 29.97 included.
    static constexpr AVRational timeBase{1, 90'000};

    static bool fail(QString *error, int status)
    {
        if (error) *error = words("The movie could not be encoded (%1).").arg(averror(status));
        return false;
    }

    bool send(const AVFrame *frame, AVFormatContext *output, QString *error)
    {
        if (const int sent = avcodec_send_frame(encoder_.get(), frame); sent < 0) return fail(error, sent);
        Packet packet(av_packet_alloc());
        for (;;) {
            const int received = avcodec_receive_packet(encoder_.get(), packet.get());
            if (received == AVERROR(EAGAIN) || received == AVERROR_EOF) return true;
            if (received < 0) return fail(error, received);
            packet->duration = durations_.take(packet->pts);
            av_packet_rescale_ts(packet.get(), encoder_->time_base, stream_->time_base);
            packet->stream_index = stream_->index;
            if (const int put = av_interleaved_write_frame(output, packet.get()); put < 0) return fail(error, put);
        }
    }

    Codec encoder_;
    std::unique_ptr<SwsContext, Freed> sws_;
    AVStream *stream_ = nullptr;
    QHash<int64_t, int64_t> durations_;
    int64_t last_ = -1;
};
} // namespace

QVector<Layer> movieLayers(const Document &document)
{
    QVector<Layer> movies;
    for (const Layer &layer : document.layers) {
        if (!layer.movie || layer.image.isNull()) continue;
        bool visible = layer.visible;
        int depth = 0;
        for (std::optional<QUuid> parent = layer.parentId; visible && parent && depth < document.layers.size(); ++depth) {
            const auto folder = std::find_if(document.layers.cbegin(), document.layers.cend(), [&](const Layer &each) { return each.id == *parent; });
            if (folder == document.layers.cend()) break;
            visible = folder->visible;
            parent = folder->parentId;
        }
        if (visible) movies.append(layer);
    }
    return movies;
}

bool isAvailable() { return videoEncoder(false) && av_guess_format("mov", nullptr, nullptr); }

double share(MovieQuality quality) { return quality == MovieQuality::High ? 1 : quality == MovieQuality::Medium ? .5 : .25; }

QSize encodedSize(const QSize &size) { return {std::max(2, size.width() & ~1), std::max(2, size.height() & ~1)}; }

qint64 estimatedSize(const Document &document, const QSize &size, QString *error)
{
    if (std::max(size.width(), size.height()) > maxSide) {
        if (error) *error = words("MOV export supports up to 8,192 pixels per side. Export a smaller size.");
        return 0;
    }
    const std::vector<Playing> movies = openMovies(document, error);
    if (movies.empty()) return 0;
    const Playing &main = movies[longest(movies)];
    const MovieDecoder::Info &info = main.decoder->info();
    const QSize encoded = encodedSize(size);
    const AVCodec *codec = videoEncoder(isLarge(encoded));
    double rate = bitRate(encoded, info.frameRate, codec && codec->id == AV_CODEC_ID_HEVC);
    // Footage that took little room to begin with takes about as much again.
    const double file = double(QFileInfo(main.path).size()) * 8 / info.duration;
    const double pixels = double(encoded.width()) * encoded.height() / std::max(1.0, double(info.size.width()) * info.size.height());
    rate = std::min(rate, std::max(300'000.0, file * 1.3 * std::max(1.0, pixels)));
    return std::llround((rate + (info.hasAudio ? 160'000 : 0)) / 8 * info.duration);
}

bool write(const Document &document, const QSize &size, MovieQuality quality, const QColor &background, const QString &path,
           QString *error, const std::function<bool(double)> &progress)
{
    if (error) error->clear();
    const auto fail = [error](const QString &message) { if (error) *error = message; return false; };
    // The encoders tell the terminal their statistics otherwise.
    if (av_log_get_level() > AV_LOG_ERROR) av_log_set_level(AV_LOG_ERROR);
    if (std::max(size.width(), size.height()) > maxSide) return fail(words("MOV export supports up to 8,192 pixels per side. Export a smaller size."));
    std::vector<Playing> movies = openMovies(document, error);
    if (movies.empty()) return false;
    const size_t main = longest(movies);
    const MovieDecoder::Info info = movies[main].decoder->info();
    const QSize encoded = encodedSize(size);

    // In a folder of its own beside the file, so moving it in is one step and nothing is left behind.
    QTemporaryDir folder(QFileInfo(path).absolutePath() + QStringLiteral("/.compositor-export-XXXXXX"));
    if (!folder.isValid()) return fail(words("The movie can’t be written there: %1").arg(folder.errorString()));
    const QString file = folder.filePath(QStringLiteral("movie.mov"));
    {
        Output output;
        const QByteArray name = QFile::encodeName(file);
        int status = avformat_alloc_output_context2(&output.format, nullptr, "mov", name.constData());
        if (status >= 0) status = avio_open(&output.format->pb, name.constData(), AVIO_FLAG_WRITE);
        if (status < 0) return fail(words("The movie could not be written (%1).").arg(averror(status)));
        Picture picture;
        Sound sound;
        if (!picture.open(encoded, quality, info.frameRate, output.format, error)) return false;
        if (info.hasAudio && !sound.open(movies[main].path, movies[main].decoder->startTime(), output.format, error)) return false;
        if (status = avformat_write_header(output.format, nullptr); status < 0) return fail(words("The movie could not be written (%1).").arg(averror(status)));

        // Frames are read and encoded in order, and a few drawn at once between.
        struct Drawing { std::future<QImage> image; double start, duration; };
        std::deque<Drawing> drawings;
        const bool big = qint64(document.canvasSize.width()) * document.canvasSize.height() > 12'000'000;
        const size_t atOnce = big ? 2 : size_t(std::clamp(QThread::idealThreadCount() / 3, 2, 4));
        const auto encodeFirst = [&] {
            Drawing first = std::move(drawings.front());
            drawings.pop_front();
            const QImage image = first.image.get();
            if (image.isNull()) return fail(words("A frame of the movie could not be drawn."));
            return picture.write(image, first.start, first.duration, output.format, error) && sound.write(output.format, first.start + first.duration, error);
        };
        for (Playing &movie : movies) movie.decoder->startReading();
        while (const std::optional<double> start = movies[main].decoder->nextTime()) {
            if (progress && !progress(std::clamp(*start / info.duration, 0.0, 1.0))) { if (error) error->clear(); return false; }
            QHash<QUuid, QImage> frames;
            double end = info.duration;
            for (size_t i = 0; i < movies.size(); ++i) {
                // The longest gives the times; another shows its own frame for each, and holds its last one.
                bool moved = false;
                if (i == main) { moved = movies[i].decoder->readNext(); end = movies[i].decoder->nextTime().value_or(info.duration); }
                else while (movies[i].decoder->nextTime().value_or(1e300) <= *start + 1e-6 || movies[i].shown.isNull()) {
                    if (!movies[i].decoder->readNext()) break;
                    moved = true;
                    if (movies[i].shown.isNull() && movies[i].decoder->nextTime().value_or(1e300) > *start + 1e-6) break;
                    if (movies[i].shown.isNull()) movies[i].shown = QImage(1, 1, QImage::Format_RGBA8888_Premultiplied);
                }
                if (moved) movies[i].shown = movies[i].decoder->currentImage();
                if (movies[i].shown.isNull()) return fail(words("The movie for “%1” could not be read.").arg(movies[i].name));
                frames.insert(movies[i].id, movies[i].shown);
            }
            drawings.push_back({std::async(std::launch::async, [&document, frames, encoded, background] { return drawn(document, frames, encoded, background); }),
                                std::max(0.0, *start), std::max(0.0, end - *start)});
            if (drawings.size() >= atOnce && !encodeFirst()) return false;
        }
        while (!drawings.empty()) if (!encodeFirst()) return false;
        if (!movies[main].decoder->readError().isEmpty()) return fail(movies[main].decoder->readError());
        if (!picture.finish(output.format, error) || !sound.write(output.format, 1e300, error)) return false;
        if (status = av_write_trailer(output.format); status < 0) return fail(words("The movie could not be written (%1).").arg(averror(status)));
        if (status = avio_closep(&output.format->pb); status < 0) return fail(words("The movie could not be written (%1).").arg(averror(status)));
    }
    if (progress && !progress(1)) return false;
    const QByteArray from = QFile::encodeName(file), to = QFile::encodeName(path);
    if (std::rename(from.constData(), to.constData()) != 0) return fail(words("The movie can’t be written there: %1").arg(QString::fromLocal8Bit(std::strerror(errno))));
    return true;
}

} // namespace compositor::MovieExporter
