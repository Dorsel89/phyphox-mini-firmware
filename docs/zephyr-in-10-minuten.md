# Zephyr in 10 Minuten

Zephyr ist ein Echtzeitbetriebssystem für Mikrocontroller. Die Firmware benutzt vier Dinge,
die in normaler Programmierung kein Gegenstück haben: Devicetree, Kconfig, Threads/Work Queues
und Interrupts. Jedes bekommt hier ein Beispiel aus diesem Projekt.

## Devicetree: welche Hardware gibt es?

Das Devicetree beschreibt die Hardware in einer Textdatei: welcher Chip an welchem Bus hängt,
mit welcher Adresse und welchem Interrupt-Pin. Der C-Code fragt das Devicetree ab, statt Adressen
und Pins fest einzutragen. Ein anderes Board braucht dann nur eine andere `.dts`-Datei.

Auszug aus [phyfob.dts](../boards/phyphox/phyfob/phyfob.dts):

```dts
&i2c0 {
	compatible = "nordic,nrf-twim";
	status = "okay";
	clock-frequency = <I2C_BITRATE_STANDARD>;

	hdc1080: hdc1080@40 {
		compatible = "ti,hdc";
		reg = <0x40>;
		zephyr,deferred-init;
	};

	bmp581: bmp581@46 {
		compatible = "bosch,bmp581";
		reg = <0x46>;
		int-gpios = <&gpio0 17 GPIO_ACTIVE_HIGH>;
	};
};
```

- `&i2c0` ändert den I2C-Bus 0 des Chips. `status = "okay"` schaltet ihn ein.
- Jeder Knoten darunter ist ein Sensor. `compatible` wählt Treiber und Binding, `reg` ist die I2C-Adresse.
- Ein **Binding** (`.yaml`) sagt, welche Eigenschaften ein Knoten haben darf. Eigene Bindings liegen in
  [dts/bindings/](../dts/bindings/).
- **Aliase** geben Knoten feste Namen für den Code:

```dts
aliases {
	pressure-sensor = &bmp581;
	humidity-sensor = &hdc1080;
};
```

Im C-Code (aus [hdc1080.c](../app/src/sensors/hdc1080/hdc1080.c)):

```c
static const struct device *const dev = DEVICE_DT_GET(DT_ALIAS(humidity_sensor));
```

Der Sensor-Code kennt weder Bus noch Adresse. Die Datei enthält auch das Flash-Layout
(`&flash0`, `&ext_flash` mit `partitions`).

## Kconfig: welche Funktionen werden gebaut?

Kconfig sind Schalter und Zahlenwerte, die beim Bauen feststehen. Sie stehen in `.conf`-Dateien
(z. B. [app/prj.conf](../app/prj.conf)) und werden in `Kconfig`-Dateien definiert. Im Code erscheinen
sie als `CONFIG_...`.

Aus [app/src/sensors/Kconfig](../app/src/sensors/Kconfig):

```kconfig
config PHYFOB_SENSOR_WORKQ_STACK_SIZE
	int "Stack size of the sensor work queue"
	default 2048
	help
	  All sensor modules do their bus accesses on this one work queue.
	  Measure with overlays/debug.conf (thread analyzer) before shrinking.
```

Der Wert wird in [sensor_common.c](../app/src/sensors/sensor_common.c) benutzt:
`K_THREAD_STACK_DEFINE(sensor_wq_stack, CONFIG_PHYFOB_SENSOR_WORKQ_STACK_SIZE);`.
Jedes Modul hat so seine eigene `Kconfig` mit Namen `PHYFOB_<MODUL>_...`. Module lassen sich damit
ein- und ausschalten (`CONFIG_PHYFOB_SENSOR_HDC1080=n`). Der Wert aus `prj.conf` oder der Debug-Datei
hat Vorrang vor `default`.

## Threads und Work Queues: wer führt den Code aus?

Zephyr führt Code in **Threads** aus. Jeder Thread hat einen eigenen Stack und eine Priorität.
Für kurze Aufgaben gibt es **Work Queues**: ein Thread wartet auf Arbeitspakete (`k_work`)
und arbeitet sie nacheinander ab. Wer ein Paket einreiht, wartet nicht.

Die Sensoren haben eine eigene Work Queue (aus [sensor_common.c](../app/src/sensors/sensor_common.c)):

```c
K_THREAD_STACK_DEFINE(sensor_wq_stack, CONFIG_PHYFOB_SENSOR_WORKQ_STACK_SIZE);
static struct k_work_q sensor_wq;
...
k_work_queue_start(&sensor_wq, sensor_wq_stack, K_THREAD_STACK_SIZEOF(sensor_wq_stack),
		   CONFIG_PHYFOB_SENSOR_WORKQ_PRIORITY, &cfg);
```

Vorteil: Alle Zugriffe auf SPI und I2C laufen in einem Thread. Zwei Sensoren
können sich nie in die Quere kommen, und die Module brauchen keine Sperren
(siehe [Architektur](architektur.md)). `k_work_delayable` ist ein Arbeitspaket mit
Verzögerung. Die Messschleife des HDC1080 ist so gebaut: Sie plant sich selbst neu ein.

## Interrupts: Hardware meldet sich

Ein Interrupt unterbricht den Prozessor, sobald ein Pin umschaltet. Der Handler muss kurz sein.
Er soll nur notieren, was passiert ist, und die Arbeit an einen Thread übergeben.

In diesem Projekt stehen die Interrupt-Pins im Devicetree: `int-gpios` beim BMP581 (P0.17) und
`irq-gpios` beim LSM6DSR (P0.11). Die GPIO-Bank erkennt Flanken mit dem Pin-SENSE-Mechanismus.
Das kostet nach Kommentar in der Datei weniger Strom als GPIOTE-Kanäle:

```dts
&gpio0 {
	status = "okay";
	sense-edge-mask = <0xffffffff>;
};
```

Die Übergabe „kurz im Kontext des Aufrufers, Rest im eigenen Thread“ gilt auch für zbus-Listener.
Beispiel aus `sensor_common.c`: Der Listener für neue Konfigurationen kopiert den Wert und reiht
ein Arbeitspaket ein:

```c
k_work_submit_to_queue(&sensor_wq, &cfg_work);
```

!!! note "Noch offen"
    Wie die Sensor-Module ihre Interrupts im Einzelnen bearbeiten (BMP581 Data-Ready,
    LSM6DSR FIFO-Watermark), ist hier noch nicht beschrieben. Die Beschreibung folgt auf den
    Modulseiten, sobald der Code stabil ist.

## Wo im Code?

- [boards/phyphox/phyfob/phyfob.dts](../boards/phyphox/phyfob/phyfob.dts) – Devicetree des Boards
- [boards/phyphox/phyfob/phyfob-pinctrl.dtsi](../boards/phyphox/phyfob/phyfob-pinctrl.dtsi) – Pin-Zuordnung
- [dts/bindings/](../dts/bindings/) – eigene Bindings
- [app/src/sensors/Kconfig](../app/src/sensors/Kconfig) – Beispiel für Modul-Kconfig
- [app/src/sensors/sensor_common.c](../app/src/sensors/sensor_common.c) – Work Queue der Sensoren
- [app/prj.conf](../app/prj.conf) – Release-Einstellungen
