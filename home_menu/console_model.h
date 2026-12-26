#pragma once
// Which 3DS the programs see (console_model.cpp).

namespace console_model {

// cfg GetSystemModel's numbering
enum { MODEL_3DS = 0, MODEL_3DSXL = 1, MODEL_NEW3DS = 2, MODEL_2DS = 3, MODEL_NEW3DSXL = 4, MODEL_NEW2DSXL = 5 };

int model();
bool is_new(); // a New 3DS, New 3DS XL or New 2DS XL

} // namespace console_model
