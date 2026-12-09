#pragma once
#define WIDTH 8
#define ADD_ONE(x) ((x) + 1)

declare inc_add_%WIDTH% {
    input din[WIDTH];
    output dout[WIDTH];
}
module inc_add_%WIDTH% {
    dout = ADD_ONE(din);
}
