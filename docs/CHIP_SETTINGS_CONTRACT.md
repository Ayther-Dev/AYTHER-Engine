# Contrato de Ajustes del Chip 1.0 (RF-3.3, RF-3.4, D-14)

Este documento define el contrato **1.0** entre `AYTHER-Engine` y los proveedores de emulación para entregar una instantánea `AytherChipSettingsSnapshot` cuando se restaura un estado sin estado de audio de AYTHER (RF-3.3).

## Estructura (`AytherChipSettingsSnapshot`)

- `fm_regs[512]`: 2 bancos × 256 registros YM2612.
- `psg_freq[4]`: frecuencias SN76489 de 10 bits (`0..1023`).
- `psg_atten[4]`: atenuaciones SN76489 de 4 bits (`0..15`).
- `dac_enabled`: `0` o `1`.
- `fm_trusted_mask`: máscara de 6 bits (`0..0x3F`, canales FM 0..5).
- `psg_trusted_mask`: máscara de 4 bits (`0..0x0F`, canales PSG 0..3).
- `dac_trusted`: `0` o `1`.

## Transporte por proveedor

1. **Núcleo libretro de AYTHER**: expone una región nueva de memoria/capacidad en la ABI de AYTHER que devuelve `AytherChipSettingsSnapshot` sin modificar los estados de guardado existentes.
2. **Tessera**: expone una región de observación con la misma estructura y versión de contrato `1.0`.

## Respaldo por ausencia de capacidad (RF-3.1)

Si el proveedor no declara la capacidad (`ChipSettingsProvider::supported == false`) o falla la consulta, el Engine siembra máscaras de confianza en cero (`RF-3.1`) y emite el aviso único `CHIP_PROVIDER_UNSUPPORTED` sin abortar la restauración.
