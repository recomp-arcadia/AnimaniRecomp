#ifndef ANIMANI_NV2A_D3D11_BACKEND_H
#define ANIMANI_NV2A_D3D11_BACKEND_H

#include <stdbool.h>
#include "config.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Returns true when the native D3D11 GPU backend should be used (Windows,
 * neither RECOMP_HEADLESS=1 nor RECOMP_SW_RASTER=1 set). */
bool animani_d3d11_backend_enabled(void);

/* Register the D3D11 NV2A backend with nv2a_pb_exec if enabled. */
void animani_d3d11_backend_register(const AnimaniConfig *cfg);

/* Release D3D11 resources and close the backend window if created. */
void animani_d3d11_backend_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif /* ANIMANI_NV2A_D3D11_BACKEND_H */
