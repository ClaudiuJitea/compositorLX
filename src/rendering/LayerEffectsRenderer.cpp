#include "rendering/GpuRenderer.h"
#include "rendering/LayerEffectsRenderer.h"
#include "rendering/LayerRenderer.h"
#include "rendering/DeepImage.h"

#include <limits>
#include <QColor>
#include <QMutex>
#include <QMutexLocker>
#include <QPainter>

#include <algorithm>
#include <cmath>

namespace compositor {

namespace {

void boxPass1D(const float *src, float *dst, int lines, int count, int lineStep, int elementStep, int r)
{
    if (r <= 0) {
        for (int l = 0; l < lines; ++l) {
            for (int i = 0; i < count; ++i) {
                dst[l * lineStep + i * elementStep] = src[l * lineStep + i * elementStep];
            }
        }
        return;
    }
    const float scale = 1.0f / float(2 * r + 1);
    #pragma omp parallel for schedule(static)
    for (int l = 0; l < lines; ++l) {
        const int base = l * lineStep;
        double sum = 0.0;
        for (int i = -r; i <= r; ++i) {
            const int clamped = std::clamp(i, 0, count - 1);
            sum += src[base + clamped * elementStep];
        }
        for (int center = 0; center < count; ++center) {
            dst[base + center * elementStep] = float(sum * scale);
            const int leaving = std::clamp(center - r, 0, count - 1);
            const int entering = std::clamp(center + r + 1, 0, count - 1);
            sum += double(src[base + entering * elementStep]) - double(src[base + leaving * elementStep]);
        }
    }
}

void gaussianBlurFloats(std::vector<float> &buffer, int width, int height, double sigma)
{
    if (sigma <= 0.0 || buffer.empty() || width <= 0 || height <= 0) return;
    sigma = std::clamp(sigma, 0.05, 500.0);
    if (GpuRenderer::shouldAttempt({width,height},32)) {
        // Coverage is one float channel; it stays one channel on the GPU (4 bytes per pixel).
        GpuGraph graph;int at=graph.channel(std::make_shared<const std::vector<float>>(buffer),{width,height});
        if(sigma<=16) {
            const int reach=std::max(1,int(std::ceil(sigma*3)));QImage weights(reach*2+1,1,QImage::Format_RGBA32FPx4_Premultiplied);
            auto *w=reinterpret_cast<float *>(weights.bits());double total=0;
            for(int i=-reach;i<=reach;++i)total+=std::exp(-i*i/(2*sigma*sigma));
            for(int i=-reach;i<=reach;++i)for(int c=0;c<4;++c)w[(i+reach)*4+c]=float(float(std::exp(-i*i/(2*sigma*sigma)))/total);
            int table=graph.source(weights);for(int axis=0;axis<2;++axis){GpuParameters p{};p[GpuParam::Gaussian::reach]=reach;p[GpuParam::Gaussian::axis]=axis;at=graph.pass(GpuOp::Gaussian,at,table,p);}
        }else{
            const int passes=6;int lower=int(std::floor(std::sqrt(12*sigma*sigma/passes+1)));if(!(lower&1))--lower;
            const int count=qRound((12*sigma*sigma-passes*lower*lower-4*passes*lower-3*passes)/(-4.*lower-4));
            for(int pass=0;pass<passes;++pass)for(int axis=0;axis<2;++axis)at=graph.boxBlur(at,std::max(0,((pass<count?lower:lower+2)-1)/2),axis);
        }
        if(auto result=graph.executeChannel(at);result.size()==buffer.size()){buffer=std::move(result);return;}
    }
    if (sigma <= 16.0) {
        // A true Gaussian (edge pixels repeated, as Core Image's clamped blur does): three box passes have no tail, which
        // lightens a glow's falloff by a few percent against the macOS render.
        const int radius = std::max(1, int(std::ceil(sigma * 3.0)));
        std::vector<float> kernel(size_t(radius) * 2 + 1);
        double total = 0.0;
        for (int i = -radius; i <= radius; ++i) { const double w = std::exp(-(i * i) / (2.0 * sigma * sigma)); kernel[size_t(i + radius)] = float(w); total += w; }
        for (float &k : kernel) k = float(k / total);
        std::vector<float> temp(buffer.size());
        const auto sweep = [&](const float *src, float *dst, int lines, int count, int lineStep, int elementStep) {
            #pragma omp parallel for schedule(static)
            for (int l = 0; l < lines; ++l) {
                const int base = l * lineStep;
                for (int i = 0; i < count; ++i) {
                    double sum = 0.0;
                    for (int k = -radius; k <= radius; ++k) sum += double(kernel[size_t(k + radius)]) * src[base + std::clamp(i + k, 0, count - 1) * elementStep];
                    dst[base + i * elementStep] = float(sum);
                }
            }
        };
        sweep(buffer.data(), temp.data(), height, width, width, 1);
        sweep(temp.data(), buffer.data(), width, height, 1, width);
        return;
    }
    // Large sigmas: more box passes follow a Gaussian's tail closely (six stay within about a level of it).
    const int passes = 6;
    const double ideal = std::sqrt(12.0 * sigma * sigma / passes + 1.0);
    int lower = int(std::floor(ideal));
    if (!(lower & 1)) --lower;
    const int upper = lower + 2;
    const int lowerCount = qRound((12.0 * sigma * sigma - passes * lower * lower - 4.0 * passes * lower - 3.0 * passes) / (-4.0 * lower - 4.0));

    std::vector<float> temp(buffer.size());
    for (int pass = 0; pass < passes; ++pass) {
        const int w = (pass < lowerCount) ? lower : upper;
        const int boxRadius = std::max(0, (w - 1) / 2);
        boxPass1D(buffer.data(), temp.data(), height, width, width, 1, boxRadius);
        boxPass1D(temp.data(), buffer.data(), width, height, 1, width, boxRadius);
    }
}

// The last sharp coverage worked out on this thread, for the length of one render() (see coverage()).
struct CoverageMemo { qint64 key = 0; QRectF rect; QSize size; std::vector<float> levels; };
thread_local CoverageMemo coverageMemo;

struct CacheEntry {
    qint64 imageKey = 0;
    qint64 maskKey = 0;
    bool gpu = false;
    LayerEffects effects;
    QImage result;
    double inset = 0.0;
};

static QMutex s_cacheMutex;
static std::vector<CacheEntry> s_cache;

} // namespace

double LayerEffectsRenderer::margin(const LayerEffects &effects)
{
    const LayerEffects v = effects.visible();
    double m = 0.0;
    if (v.stroke && !v.stroke->inside) {
        m = std::max(m, v.stroke->size);
    }
    if (v.shadow) {
        m = std::max(m, v.shadow->distance + v.shadow->blur * 3.0);
    }
    if (v.outerGlow) {
        m = std::max(m, v.outerGlow->size * 3.0);
    }
    return std::ceil(m) + 2.0;
}

LayerTransform LayerEffectsRenderer::placed(const LayerTransform &transform, const QSize &imageSize, double inset)
{
    LayerTransform grown = transform;
    const double width = imageSize.width();
    const double height = imageSize.height();
    if (width <= inset * 2.0 || height <= inset * 2.0) {
        return transform;
    }
    grown.size = QSizeF(transform.size.width() * width / (width - inset * 2.0),
                        transform.size.height() * height / (height - inset * 2.0));
    grown.origin = QPointF(transform.center().x() - grown.size.width() / 2.0,
                           transform.center().y() - grown.size.height() / 2.0);
    return grown;
}

std::vector<float> LayerEffectsRenderer::extreme(const std::vector<float> &source, int width, int height, int reach, bool smallest)
{
    if (width <= 0 || height <= 0 || source.size() != size_t(width * height)) return {};
    const int radius = std::max(0, reach);
    // The CPU's monotonic deque is O(1) per pixel; measured on Iris Xe, the GPU only wins for small radii (direct
    // min/max), so Automatic keeps larger ones on the CPU (tools/GpuBenchmark).
    if(radius>0&&GpuRenderer::shouldAttempt({width,height},radius<=6?8:4)){
        GpuGraph graph;const int at=graph.morphology(graph.channel(std::make_shared<const std::vector<float>>(source),{width,height}),radius,smallest);
        if(auto values=graph.executeChannel(at);values.size()==source.size())return values;
    }
    std::vector<float> pass(source.size(), 0.0f);
    std::vector<float> result(source.size(), 0.0f);

    const auto sweep = [radius, smallest](const float *input, float *output, int lines, int count, int lineStep, int elementStep) {
        #pragma omp parallel
        {
        std::vector<int> queue(count);
        #pragma omp for schedule(static)
        for (int line = 0; line < lines; ++line) {
            const int base = line * lineStep;
            int head = 0, tail = 0, next = 0;
            for (int center = 0; center < count; ++center) {
                while (next <= std::min(count - 1, center + radius)) {
                    const float value = input[base + next * elementStep];
                    while (tail > head) {
                        const float previous = input[base + queue[tail - 1] * elementStep];
                        if (smallest ? (previous < value) : (previous > value)) break;
                        --tail;
                    }
                    queue[tail++] = next++;
                }
                while (head < tail && queue[head] < center - radius) {
                    ++head;
                }
                const bool outside = (center < radius || center + radius >= count);
                output[base + center * elementStep] = (smallest && outside) ? 0.0f : input[base + queue[head] * elementStep];
            }
        }
        }
    };

    sweep(source.data(), pass.data(), height, width, width, 1);
    sweep(pass.data(), result.data(), width, height, 1, width);
    return result;
}

std::vector<float> LayerEffectsRenderer::coverage(const QImage &image, const QRectF &rect, const QSize &canvasSize, double blur)
{
    const int width = canvasSize.width();
    const int height = canvasSize.height();
    if (width <= 0 || height <= 0) return {};

    std::vector<float> levels(width * height, 0.0f);
    if (image.isNull()) return levels;

    // A render asks for the same placed alpha several times (each effect starts from it): it is kept for that render.
    CoverageMemo &last = coverageMemo;
    if (last.key == image.cacheKey() && last.rect == rect && last.size == canvasSize) {
        levels = last.levels;
    } else {
        QImage sharp(canvasSize, QImage::Format_ARGB32_Premultiplied);
        sharp.fill(Qt::transparent);
        {
            QPainter p(&sharp);
            p.setRenderHint(QPainter::SmoothPixmapTransform, true);
            p.drawImage(rect, image);
        }

        #pragma omp parallel for schedule(static)
        for (int y = 0; y < height; ++y) {
            const QRgb *line = reinterpret_cast<const QRgb *>(sharp.constScanLine(y));
            for (int x = 0; x < width; ++x) {
                levels[y * width + x] = qAlpha(line[x]) / 255.0f;
            }
        }
        last = {image.cacheKey(), rect, canvasSize, levels};
    }

    if (blur > 0.0) {
        gaussianBlurFloats(levels, width, height, blur / 2.0);
    }

    return levels;
}

std::vector<float> LayerEffectsRenderer::outerGlowCoverage(const QImage &image, const QRectF &placed, const QSize &canvasSize, const OuterGlowEffect &glow)
{
    const int width = canvasSize.width();
    const int height = canvasSize.height();
    const auto shape = coverage(image, placed, canvasSize, 0.0);
    auto soft = coverage(image, placed, canvasSize, glow.size);
    const int total = width * height;
    #pragma omp parallel for schedule(static)
    for (int i = 0; i < total; ++i) {
        soft[i] = std::clamp(soft[i] * (1.0f - shape[i]), 0.0f, 1.0f);
    }
    return soft;
}

std::vector<float> LayerEffectsRenderer::innerGlowCoverage(const QImage &image, const QRectF &placed, const QSize &canvasSize, const InnerGlowEffect &glow)
{
    const int width = canvasSize.width();
    const int height = canvasSize.height();
    auto shape = coverage(image, placed, canvasSize, 0.0);
    const auto blurred = coverage(image, placed, canvasSize, glow.size);
    const int total = width * height;
    #pragma omp parallel for schedule(static)
    for (int i = 0; i < total; ++i) {
        shape[i] = std::clamp(shape[i] * (1.0f - blurred[i]), 0.0f, 1.0f);
    }
    return shape;
}

std::vector<float> LayerEffectsRenderer::strokeCoverage(const QImage &image, const QRectF &placed, const QSize &canvasSize, const StrokeEffect &stroke)
{
    const int width = canvasSize.width();
    const int height = canvasSize.height();
    auto shape = coverage(image, placed, canvasSize, 0.0);
    // A round reach, the true distance from the shape's edge, so a circle's stroke is as thick on the diagonals and an
    // outside stroke rounds a rectangle's corners, as Photoshop's (mac 8e6bca6).
    const float reach = float(stroke.size);
    const auto distances = edgeDistances(shape, width, height, stroke.inside, int(std::ceil(reach)) + 2);
    if (distances.empty()) return shape;
    const int total = width * height;
    #pragma omp parallel for schedule(static)
    for (int i = 0; i < total; ++i) {
        // A pixel's center sits half a pixel past the edge of the nearest shape pixel, so the reach blends across the
        // pixel that straddles it.
        const float reached = std::clamp(reach + 1 - distances[i], 0.0f, 1.0f);
        shape[i] = stroke.inside ? std::max(0.0f, shape[i] - (1 - reached)) : std::max(0.0f, reached - shape[i]);
    }
    return shape;
}

std::vector<float> LayerEffectsRenderer::edgeDistances(const std::vector<float> &levels, int width, int height, bool inside, int limit)
{
    if (width <= 0 || height <= 0 || levels.size() != size_t(width) * size_t(height)) return {};
    const long long cap = limit + 1;
    const float far = float(cap * cap);
    std::vector<float> squared(levels.size(), far);
    #pragma omp parallel for schedule(static)
    for (int row = 0; row < height; ++row) {
        const size_t base = size_t(row) * width;
        const auto isTarget = [&](int x) { return (levels[base + x] >= 0.5f) != inside; };
        long long last = inside ? -1 : std::numeric_limits<long long>::min() / 2;
        for (int x = 0; x < width; ++x) {
            if (isTarget(x)) last = x;
            const long long gap = std::min(cap, x - last);
            squared[base + x] = float(gap * gap);
        }
        last = inside ? width : std::numeric_limits<long long>::max() / 2;
        for (int x = width - 1; x >= 0; --x) {
            if (isTarget(x)) last = x;
            const long long gap = std::min(cap, last - x);
            squared[base + x] = std::min(squared[base + x], float(gap * gap));
        }
    }
    std::vector<float> result(levels.size());
    #pragma omp parallel
    {
        std::vector<float> column(height), bounds(height + 1);
        std::vector<int> lowest(height);
        #pragma omp for schedule(static)
        for (int x = 0; x < width; ++x) {
            for (int y = 0; y < height; ++y) column[y] = squared[size_t(y) * width + x];
            int count = 0;
            lowest[0] = 0;
            bounds[0] = -std::numeric_limits<float>::infinity();
            bounds[1] = std::numeric_limits<float>::infinity();
            // Where the parabolas from rows q and p cross, without squaring the row numbers (Float precision).
            const auto crossing = [&](int q, int p) { return ((column[q] - column[p]) / float(q - p) + float(q + p)) / 2; };
            for (int q = 1; q < std::max(1, height); ++q) {
                float crossesAt = crossing(q, lowest[count]);
                while (crossesAt <= bounds[count]) { --count; crossesAt = crossing(q, lowest[count]); }
                ++count;
                lowest[count] = q;
                bounds[count] = crossesAt;
                bounds[count + 1] = std::numeric_limits<float>::infinity();
            }
            count = 0;
            for (int y = 0; y < height; ++y) {
                while (bounds[count + 1] < float(y)) ++count;
                const int p = lowest[count];
                float distance = float((y - p) * (y - p)) + column[p];
                if (inside) distance = std::min({distance, float((y + 1) * (y + 1)), float((height - y) * (height - y))});
                result[size_t(y) * width + x] = std::sqrt(distance);
            }
        }
    }
    return result;
}

std::vector<float> LayerEffectsRenderer::shadowCoverage(const QImage &image, const QRectF &placed, const QSize &canvasSize, const ShadowEffect &shadow)
{
    const QPointF offset = shadow.offset();
    const QRectF offsetRect = placed.translated(offset);
    return coverage(image, offsetRect, canvasSize, shadow.blur);
}

std::vector<float> LayerEffectsRenderer::innerCoverage(const QImage &image, const QRectF &placed, const QSize &canvasSize, const InnerShadowEffect &shadow)
{
    const int width = canvasSize.width();
    const int height = canvasSize.height();
    auto shape = coverage(image, placed, canvasSize, 0.0);
    const QPointF offset = shadow.offset();
    const QRectF offsetRect = placed.translated(offset);
    const auto moved = coverage(image, offsetRect, canvasSize, shadow.blur);
    const int total = width * height;
    #pragma omp parallel for schedule(static)
    for (int i = 0; i < total; ++i) {
        shape[i] = std::clamp(shape[i] * (1.0f - moved[i]), 0.0f, 1.0f);
    }
    return shape;
}

std::pair<QImage, double> LayerEffectsRenderer::render(const QImage &image, const QImage &mask, const LayerEffects &effects)
{
    const LayerEffects visible = effects.visible();
    if (visible.isEmpty() || !visible.isValid() || image.isNull()) {
        return {image, 0.0};
    }
    const double inset = margin(visible);
    const int width = image.width() + int(inset) * 2;
    const int height = image.height() + int(inset) * 2;
    if (width <= 0 || height <= 0 || qint64(width) * height > 80000000LL) {
        return {image, 0.0};
    }

    const QRectF placedRect(inset, inset, image.width(), image.height());
    const QSize canvasSize(width, height);
    struct Forget { ~Forget() { coverageMemo = {}; } } forget; // the coverage memo lasts for this render only

    QImage shown = image;
    if (!mask.isNull()) {
        shown = LayerRenderer::applyMask(image, mask, Sampling::HighQuality);
    }
    if(DeepImage::isDeep(image)) {
        QImage outside(canvasSize,QImage::Format_RGBA32FPx4_Premultiplied);outside.fill(Qt::transparent);
        QImage own(canvasSize,outside.format());own.fill(Qt::transparent);{QPainter p(&own);p.drawImage(placedRect,shown);}
        const auto shape=coverage(shown,placedRect,canvasSize,0);
        // Fill, as the 8-bit path below: what each interior effect leaves of the pixels.
        const double fillOpacity=visible.fillOpacity();const QImage pixels=fillOpacity<1?own.copy():QImage();
        std::vector<float> kept(fillOpacity<1?size_t(width)*height:0,1.0f);
        const auto fill=[&](QImage &target,double red,double green,double blue,double opacity,const std::vector<float> &cov,bool inside){
            uchar *bits=target.bits();const qsizetype stride=target.bytesPerLine();
            #pragma omp parallel for schedule(static)
            for(int y=0;y<height;++y){auto *row=reinterpret_cast<float *>(bits+y*stride);for(int x=0;x<width;++x){const int i=y*width+x;if(cov[i]<=0)continue;const double t=std::clamp(opacity*cov[i]/(inside&&shape[i]>0?shape[i]:1),0.0,1.0);float *p=row+x*4;
                if(inside){if(!kept.empty()&&&target==&own)kept[size_t(i)]*=float(1-t);p[0]=float(p[0]*(1-t)+red*p[3]*t);p[1]=float(p[1]*(1-t)+green*p[3]*t);p[2]=float(p[2]*(1-t)+blue*p[3]*t);}
                else{p[0]=float(red*t+p[0]*(1-t));p[1]=float(green*t+p[1]*(1-t));p[2]=float(blue*t+p[2]*(1-t));p[3]=float(t+p[3]*(1-t));}
            }}
        };
        if(visible.shadow){const auto &e=*visible.shadow;fill(outside,e.red,e.green,e.blue,e.opacity,shadowCoverage(shown,placedRect,canvasSize,e),false);}
        if(visible.outerGlow){const auto &e=*visible.outerGlow;fill(outside,e.red,e.green,e.blue,e.opacity,outerGlowCoverage(shown,placedRect,canvasSize,e),false);}
        if(visible.stroke&&!visible.stroke->inside){const auto &e=*visible.stroke;fill(outside,e.red,e.green,e.blue,e.opacity,strokeCoverage(shown,placedRect,canvasSize,e),false);}
        if(visible.colorOverlay){const auto &e=*visible.colorOverlay;fill(own,e.red,e.green,e.blue,e.opacity,shape,true);}
        if(visible.innerGlow){const auto &e=*visible.innerGlow;fill(own,e.red,e.green,e.blue,e.opacity,innerGlowCoverage(shown,placedRect,canvasSize,e),true);}
        if(visible.innerShadow){const auto &e=*visible.innerShadow;fill(own,e.red,e.green,e.blue,e.opacity,innerCoverage(shown,placedRect,canvasSize,e),true);}
        if(fillOpacity<1){uchar *bits=own.bits();const qsizetype stride=own.bytesPerLine();
            #pragma omp parallel for schedule(static)
            for(int y=0;y<height;++y){auto *row=reinterpret_cast<float *>(bits+y*stride);const auto *base=reinterpret_cast<const float *>(pixels.constScanLine(y));for(int x=0;x<width;++x){const float faded=kept[size_t(y)*width+x]*float(1-fillOpacity);if(faded<=0)continue;for(int c=0;c<3;++c)row[x*4+c]=std::max(0.0f,row[x*4+c]-base[x*4+c]*faded);row[x*4+3]*=1-faded;}}}
        if(visible.stroke&&visible.stroke->inside){const auto &e=*visible.stroke;fill(own,e.red,e.green,e.blue,e.opacity,strokeCoverage(shown,placedRect,canvasSize,e),true);}
        {QPainter p(&outside);p.drawImage(0,0,own);}return {outside.convertToFormat(DeepImage::canonical(image).format()),inset};
    }
    shown = shown.convertToFormat(QImage::Format_ARGB32_Premultiplied);

    QImage context(canvasSize, QImage::Format_ARGB32_Premultiplied);
    context.fill(Qt::transparent);

    const auto fill = [&](const QColor &color, double alpha, const std::vector<float> &cov) {
        if (alpha <= 0.0 || cov.empty()) return;
        const double r = color.redF();
        const double g = color.greenF();
        const double b = color.blueF();
        uchar *bits = context.bits(); // writable here, on one thread; the rows run on all cores
        const qsizetype stride = context.bytesPerLine();
        #pragma omp parallel for schedule(static)
        for (int y = 0; y < height; ++y) {
            QRgb *dst = reinterpret_cast<QRgb *>(bits + y * stride);
            for (int x = 0; x < width; ++x) {
                const float c = cov[y * width + x];
                if (c <= 0.0f) continue;
                const float srcA = std::clamp(float(alpha * c), 0.0f, 1.0f);
                const int sA = qRound(srcA * 255.0f);
                if (sA <= 0) continue;
                const int invA = 255 - sA;
                const int sR = qRound(float(r) * srcA * 255.0f);
                const int sG = qRound(float(g) * srcA * 255.0f);
                const int sB = qRound(float(b) * srcA * 255.0f);

                const QRgb d = dst[x];
                const int dR = qRed(d);
                const int dG = qGreen(d);
                const int dB = qBlue(d);
                const int dA = qAlpha(d);

                const int oR = std::min(255, sR + (dR * invA + 127) / 255);
                const int oG = std::min(255, sG + (dG * invA + 127) / 255);
                const int oB = std::min(255, sB + (dB * invA + 127) / 255);
                const int oA = std::min(255, sA + (dA * invA + 127) / 255);

                dst[x] = qRgba(oR, oG, oB, oA);
            }
        }
    };

    // 1. Drop Shadow
    if (visible.shadow && visible.shadow->opacity > 0.0) {
        const auto alpha = shadowCoverage(shown, placedRect, canvasSize, *visible.shadow);
        const QColor col = QColor::fromRgbF(visible.shadow->red, visible.shadow->green, visible.shadow->blue);
        fill(col, visible.shadow->opacity, alpha);
    }

    // 2. Outer Glow
    if (visible.outerGlow && visible.outerGlow->opacity > 0.0) {
        const auto alpha = outerGlowCoverage(shown, placedRect, canvasSize, *visible.outerGlow);
        const QColor col = QColor::fromRgbF(visible.outerGlow->red, visible.outerGlow->green, visible.outerGlow->blue);
        fill(col, visible.outerGlow->opacity, alpha);
    }

    // 3. Outside Stroke
    if (visible.stroke && !visible.stroke->inside && visible.stroke->size > 0.0 && visible.stroke->opacity > 0.0) {
        const auto alpha = strokeCoverage(shown, placedRect, canvasSize, *visible.stroke);
        const QColor col = QColor::fromRgbF(visible.stroke->red, visible.stroke->green, visible.stroke->blue);
        fill(col, visible.stroke->opacity, alpha);
    }

    // Recolor on the layer's own alpha, then composite this surface over the outer effects.
    QImage outside = context;
    context.fill(Qt::transparent);
    { QPainter p(&context); p.drawImage(placedRect, shown); }
    // Fill (mac bae2e81 MetalLayerEffects compose): the pixels as placed, and how much of them each interior effect
    // leaves showing, so the pixels alone can fade while the effects laid on them keep their strength.
    const double fillOpacity = visible.fillOpacity();
    const QImage pixels = fillOpacity < 1 ? context.copy() : QImage();
    std::vector<float> kept(fillOpacity < 1 ? size_t(width) * height : 0, 1.0f);
    const auto recolor = [&](const QColor &color, double opacity, const std::vector<float> &cov) {
        const auto shape = coverage(shown, placedRect, canvasSize, 0.0);
        uchar *bits = context.bits(); // writable here, on one thread; the rows run on all cores
        const qsizetype stride = context.bytesPerLine();
        #pragma omp parallel for schedule(static)
        for (int y=0; y<height; ++y) {
            auto *row = reinterpret_cast<QRgb *>(bits + y * stride);
            for (int x=0; x<width; ++x) {
                const int i=y*width+x;
                if (shape[i]<=0) continue;
                const double a=std::clamp(opacity*cov[i]/shape[i],0.0,1.0);
                if (!kept.empty()) kept[size_t(i)] *= float(1 - a);
                const QRgb src=row[x];
                row[x]=qRgba(qRound(qRed(src)*(1-a)+color.redF()*qAlpha(src)*a),
                             qRound(qGreen(src)*(1-a)+color.greenF()*qAlpha(src)*a),
                             qRound(qBlue(src)*(1-a)+color.blueF()*qAlpha(src)*a),qAlpha(src));
            }
        }
    };

    // 5. Color Overlay
    if (visible.colorOverlay && visible.colorOverlay->opacity > 0.0) {
        const auto shape = coverage(shown, placedRect, canvasSize, 0.0);
        const QColor col = QColor::fromRgbF(visible.colorOverlay->red, visible.colorOverlay->green, visible.colorOverlay->blue);
        recolor(col, visible.colorOverlay->opacity, shape);
    }

    // 6. Inner Glow
    if (visible.innerGlow && visible.innerGlow->opacity > 0.0) {
        const auto insideGlow = innerGlowCoverage(shown, placedRect, canvasSize, *visible.innerGlow);
        const QColor col = QColor::fromRgbF(visible.innerGlow->red, visible.innerGlow->green, visible.innerGlow->blue);
        recolor(col, visible.innerGlow->opacity, insideGlow);
    }

    // 7. Inner Shadow
    if (visible.innerShadow && visible.innerShadow->opacity > 0.0) {
        const auto insideShadow = innerCoverage(shown, placedRect, canvasSize, *visible.innerShadow);
        const QColor col = QColor::fromRgbF(visible.innerShadow->red, visible.innerShadow->green, visible.innerShadow->blue);
        recolor(col, visible.innerShadow->opacity, insideShadow);
    }

    // Fill fades only the pixels: the effects laid on them stay, so at 0% they are all that is left, kept to the
    // layer's shape (Photoshop's Fill opacity).
    if (fillOpacity < 1) {
        uchar *bits = context.bits(); const qsizetype stride = context.bytesPerLine();
        #pragma omp parallel for schedule(static)
        for (int y = 0; y < height; ++y) {
            auto *row = reinterpret_cast<QRgb *>(bits + y * stride);
            const auto *own = reinterpret_cast<const QRgb *>(pixels.constScanLine(y));
            for (int x = 0; x < width; ++x) {
                const float faded = kept[size_t(y) * width + x] * float(1 - fillOpacity);
                if (faded <= 0) continue;
                const QRgb source = row[x], pixel = own[x];
                row[x] = qRgba(std::clamp(qRound(qRed(source) - qRed(pixel) * faded), 0, 255),
                               std::clamp(qRound(qGreen(source) - qGreen(pixel) * faded), 0, 255),
                               std::clamp(qRound(qBlue(source) - qBlue(pixel) * faded), 0, 255),
                               std::clamp(qRound(qAlpha(source) * (1 - faded)), 0, 255));
            }
        }
    }

    // 8. Inside Stroke
    if (visible.stroke && visible.stroke->inside && visible.stroke->size > 0.0 && visible.stroke->opacity > 0.0) {
        const auto alpha = strokeCoverage(shown, placedRect, canvasSize, *visible.stroke);
        const QColor col = QColor::fromRgbF(visible.stroke->red, visible.stroke->green, visible.stroke->blue);
        fill(col, visible.stroke->opacity, alpha);
    }

    { QPainter p(&outside); p.drawImage(0,0,context); }
    return {outside, inset};
}

std::pair<QImage, double> LayerEffectsRenderer::cached(const QImage &image, const QImage &mask, const LayerEffects &effects)
{
    const LayerEffects visible = effects.visible();
    if (visible.isEmpty() || !visible.isValid() || image.isNull()) {
        return {image, 0.0};
    }
    const qint64 imgKey = image.cacheKey();
    const qint64 mskKey = mask.isNull() ? 0 : mask.cacheKey();
    // GPU and CPU results may differ in the last bit; committed (CPU) renders never reuse a GPU one.
    const bool gpu = GpuRenderer::backend() != RenderBackend::Cpu;

    {
        QMutexLocker locker(&s_cacheMutex);
        for (auto it = s_cache.begin(); it != s_cache.end(); ++it) {
            if (it->imageKey == imgKey && it->maskKey == mskKey && it->gpu == gpu && it->effects == visible) {
                return {it->result, it->inset};
            }
        }
    }

    auto rendered = render(image, mask, effects);

    {
        QMutexLocker locker(&s_cacheMutex);
        if (s_cache.size() >= 8) {
            s_cache.erase(s_cache.begin());
        }
        s_cache.push_back({imgKey, mskKey, gpu, visible, rendered.first, rendered.second});
    }

    return rendered;
}

void LayerEffectsRenderer::clearCache()
{
    QMutexLocker locker(&s_cacheMutex);
    s_cache.clear();
}

} // namespace compositor
