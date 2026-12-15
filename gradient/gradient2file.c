#include <stdio.h>
#include <math.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// Функция перевода HSV в RGB
// H: [0, 360], S: [0, 1], V: [0, 1]
void hsv_to_rgb(double h, double s, double v, unsigned char *r, unsigned char *g, unsigned char *b) {
    double c = v * s;
    double x = c * (1.0 - fabs(fmod(h / 60.0, 2.0) - 1.0));
    double m = v - c;
    double r1, g1, b1;

    if (h >= 0 && h < 60) {
        r1 = c; g1 = x; b1 = 0;
    } else if (h >= 60 && h < 120) {
        r1 = x; g1 = c; b1 = 0;
    } else if (h >= 120 && h < 180) {
        r1 = 0; g1 = c; b1 = x;
    } else if (h >= 180 && h < 240) {
        r1 = 0; g1 = x; b1 = c;
    } else if (h >= 240 && h < 300) {
        r1 = x; g1 = 0; b1 = c;
    } else {
        r1 = c; g1 = 0; b1 = x;
    }

    *r = (unsigned char)((r1 + m) * 255);
    *g = (unsigned char)((g1 + m) * 255);
    *b = (unsigned char)((b1 + m) * 255);
}

int main() {
    const int width = 500;
    const int height = 500;
    const double cx = width / 2.0;
    const double cy = height / 2.0;
    const double radius = 220.0;

    FILE *fp = fopen("color_wheel.ppm", "wb");
    if (!fp) return 1;

    // Заголовок формата PPM
    fprintf(fp, "P6\n%d %d\n255\n", width, height);

    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            double dx = x - cx;
            double dy = y - cy;
            double dist = sqrt(dx * dx + dy * dy);

            unsigned char r = 30, g = 30, b = 30; // Тёмно-серый фон

            if (dist <= radius) {
                // Угол в радианах -> переводим в градусы [0, 360]
                double angle = atan2(dy, dx) * 180.0 / M_PI;
                if (angle < 0) angle += 360.0;

                // Насыщенность зависит от расстояния до центра [0, 1]
                double sat = dist / radius;

                hsv_to_rgb(angle, sat, 1.0, &r, &g, &b);

                // Необязательно: сглаживание (anti-aliasing) края круга
                if (dist > radius - 1.5) {
                    double alpha = (radius - dist) / 1.5;
                    if (alpha < 0) alpha = 0;
                    r = (unsigned char)(r * alpha + 30 * (1.0 - alpha));
                    g = (unsigned char)(g * alpha + 30 * (1.0 - alpha));
                    b = (unsigned char)(b * alpha + 30 * (1.0 - alpha));
                }
            }

            fwrite(&r, 1, 1, fp);
            fwrite(&g, 1, 1, fp);
            fwrite(&b, 1, 1, fp);
        }
    }

    fclose(fp);
    return 0;
}