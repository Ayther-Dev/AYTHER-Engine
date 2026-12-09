# Unidad de `cycle` en `AUDIO_WRITES`

**Estado:** fijado para la spec 013 (T-1.13, R-2, D-28).
**Última verificación:** 2026-12-09

## Definición

El campo `cycle` (`uint32_t`) de `AytherAudioWrite` (ABI libretro `ayther_audio_write_v1` y región de observación de Tessera `tessera_obs_audio_write_v1`) representa el **instante entero en ciclos maestros dentro del frame actual**, medido desde el comienzo del frame (`0` hasta `cycles_per_frame - 1`):

- **NTSC (59,92 Hz, 262 líneas):** `896.040` ciclos maestros por frame.
- **PAL (49,70 Hz, 313 líneas):** `1.070.460` ciclos maestros por frame.
- **Orden en el frame:** las escrituras dentro de un mismo frame llegan en orden no decreciente de `cycle`.

## Proveedores

1. **Núcleo libretro de AYTHER (`ayther_test_core` / Genesis Plus GX):** entrega `ayther_audio_write_v1` en `AYTHER_REGION_AUDIO_WRITES` (`0x109`) con `cycle` en ciclos maestros dentro del frame (`test_core` emite `i * 421`).
2. **Tessera (`tessera_obs_audio_write_v1`):** entrega el mismo layout de 8 bytes (`cycle`, `addr`, `data`, `chip`) en `TESSERA_OBS_REGION_AUDIO_WRITES` (`11`), usando la misma unidad de ciclos dentro del frame.
