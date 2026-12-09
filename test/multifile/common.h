#define COMMON_W 8
param_int COMMON_BIAS = 3;

struct CommonPair {
    hi[4];
    lo[4];
};

declare Child {
    input x[COMMON_W];
    output y[COMMON_W];
}
