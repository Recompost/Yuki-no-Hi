/* sh4_approx.h -- the vendored bit-exact SH-4 FIPR/FTRV/FSCA/FSRRA model
 * (third_party/sh4_fpu_approx/sh4_fpu_approx.h, MIT, Stefanos Kornilios
 * Mitsis Poiitidis), included with its public names renamed to sh4ax_* so
 * they do not collide with the runtime's own sh4_fipr/sh4_ftrv/sh4_fsca/
 * sh4_fsrra (which take an sh4_ctx).  The header itself is unmodified. */
#ifndef SH4_APPROX_H
#define SH4_APPROX_H

#define sh4_fipr      sh4ax_fipr
#define sh4_fipr_ex   sh4ax_fipr_ex
#define sh4_fipr_f    sh4ax_fipr_f
#define sh4_ftrv      sh4ax_ftrv
#define sh4_ftrv_ex   sh4ax_ftrv_ex
#define sh4_fsca      sh4ax_fsca
#define sh4_fsca_ex   sh4ax_fsca_ex
#define sh4_fsca_f    sh4ax_fsca_f
#define sh4_fsca_sin  sh4ax_fsca_sin
#define sh4_fsca_cos  sh4ax_fsca_cos
#define sh4_fsrra     sh4ax_fsrra
#define sh4_fsrra_ex  sh4ax_fsrra_ex
#define sh4_fsrra_f   sh4ax_fsrra_f
#include "../../third_party/sh4_fpu_approx/sh4_fpu_approx.h"
#undef sh4_fipr
#undef sh4_fipr_ex
#undef sh4_fipr_f
#undef sh4_ftrv
#undef sh4_ftrv_ex
#undef sh4_fsca
#undef sh4_fsca_ex
#undef sh4_fsca_f
#undef sh4_fsca_sin
#undef sh4_fsca_cos
#undef sh4_fsrra
#undef sh4_fsrra_ex
#undef sh4_fsrra_f

#endif
