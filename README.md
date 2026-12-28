# Daft Punk Helmets

Full-scale, wearable replicas of both Daft Punk helmets, with hand-finished 3D-printed shells, vacuum-formed tinted visors, and battery-powered LED displays.

<p align="center">
  <img src="media/both-helmets.gif" width="270" alt="Both helmets worn side by side at night">
  <img src="media/guyman-visor.gif" width="270" alt="Guy-Manuel helmet with rainbow bars on both sides of the visor">
</p>
<p align="center">
  <img src="media/thomas-scroll.gif" width="480" alt="Thomas helmet with red animations on the visor and a glowing ear ring">
</p>

**Guy-Manuel:** Arduino Nano (ATmega328P), MAX9814 microphone, and 56 WS2812B LEDs across two side panels. A 128-point fixed-point FFT splits live audio into 7 bands. Modes include EQ bars, a volume meter, and self-playing Tetris.

**Thomas:** Arduino Nano 33 BLE Rev2, a 20×5 LED visor matrix, and two 24-LED ear rings (148 LEDs total). It is controlled from the Bluefruit LE Connect app, with scrolling text, blinking eyes, a scanner, a heartbeat, and more.

Firmware is in [`code/`](code), and links to the models are in [`models/`](models).

Helmet models by [Nathan720](https://www.thingiverse.com/thing:7187485) and glove models by [KingHelps](https://www.thingiverse.com/thing:177614) on Thingiverse. This is an unofficial fan project, not affiliated with Daft Punk.

[Watch my compilation video!] (https://www.linkedin.com/feed/update/urn:li:activity:7527538068032204801/)