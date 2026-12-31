/* Standalone wasm32 leaf functions. Fixed linear memory keeps JS views valid. */
static double rows[5760 * 5], bins[240];
double *pulse_rows(void) { return rows; }
double *pulse_output(void) { return bins; }
unsigned pulse_bins(const double *in, unsigned len, double *out, unsigned cap, unsigned span) {
    unsigned n = cap / 4, accepted = 0;
    if (!span || !n || in != rows || out != bins || len > 5760 * 5 || cap > 240)
        return 0;
    for (unsigned i = 0; i < cap; i++)
        out[i] = 0;
    for (unsigned i = 0; i + 4 < len; i += 5) {
        double age = in[i];
        if (!(age >= 0 && age < span))
            continue;
        unsigned idx = (n - 1 - (unsigned)((unsigned long long)age * n / span)) * 4;
        for (unsigned j = 0; j < 4; j++)
            out[idx + j] += in[i + j + 1];
        accepted++;
    }
    return accepted;
}
double pulse_curve(double a, double b, double c, double d, double t) {
    double u = 1 - t;
    return a * u * u * u + 3 * b * t * u * u + 3 * c * t * t * u + d * t * t * t;
}
