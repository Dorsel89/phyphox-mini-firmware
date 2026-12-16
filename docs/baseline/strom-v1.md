# Stromverbrauch phyphox:mini, Referenzmessung v1

Ausgangswerte der Firmware vor dem Rework. Spalten werden mit dem PPK2 ausgefüllt.

| Zustand | Mittelwert µA | Median µA | Spitze mA | Messdauer s | Bemerkung |
|---------|---------------|-----------|-----------|-------------|-----------|
| power_down | ≈ 5,5 | | | | frühere Messung, mit PPK2 bestätigen |
| advertising_idle | ≈ 12,7 | | | | 2 s Advertising-Intervall; frühere Messung, mit PPK2 bestätigen |
| advertising_fast | | | | | |
| connected_idle | | | | | |
| bmp581_stream | | | | | |
| lsm6dsr_104hz | | | | | |
| lsm6dsr_6667hz | | | | | |
| hdc1080_1s | | | | | |
| stcc4_1s | | | | | |
| datalog_write | | | | | |

## So wird gemessen

Aufbau, Verkabelung und Aufruf stehen in [tools/power/README.md](../../tools/power/README.md).
Messplan: `tools/power/plan_v1_baseline.json`. Die Werte stammen aus `summary.csv`
und den JSON-Dateien in `tools/power/results/`.
