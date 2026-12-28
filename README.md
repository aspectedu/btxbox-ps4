# btxbox: mando Xbox Series por Bluetooth en la PS4

Payload para PS4 con GoldHEN que conecta un mando Xbox Series X|S sin cables,
usando un adaptador Bluetooth USB puesto en la consola. No necesita PC ni móvil
mientras juegas.

## Estado

| Función | Estado |
|---|---|
| Emparejar, reconectar solo, botones, sticks y gatillos | Probado |
| Vibración (mando y gatillos) y probador web | **Sin probar en consola** |
| Modo reposo y arranque automático | Sin probar |

Probado solo en **firmware 14.02** con un adaptador **CSR8510 A10** (`0a12:0001`).

## Instalación

1. Pon el adaptador Bluetooth en un USB de la PS4.
2. Sube `btxbox.elf` (de [Releases](../../releases)) por FTP a `/data/payloads/`.
3. Ejecútalo desde Payloader LaunchPad de GoldHEN, o añádelo al arranque en
   `/data/GoldHEN/payloads.ini`:

   ```ini
   [AutoRun]
   /user/data/payloads/btxbox.elf = 1
   ```
4. Abre `http://IP-DE-TU-PS4:4265`, mantén pulsado el botón de emparejar del
   mando y pulsa **Emparejar**.
5. En la PS4 elige tu usuario en "¿Quién está usando este mando?".

Las siguientes veces basta con encender el mando.

## Botones

| Xbox | PS4 |
|---|---|
| A, B, X, Y | Cruz, Círculo, Cuadrado, Triángulo |
| LB, RB, LT, RT | L1, R1, L2, R2 |
| Xbox | PS |
| Menú | Options |
| Ver | Clic del panel táctil |
| Compartir | Share |

## Avisos

- La web **no tiene contraseña**: cualquiera en tu red puede usarla.
- El registro queda en `/data/btxbox/btxbox.log`.
- Es software experimental; úsalo bajo tu responsabilidad.
- Lee [THIRD_PARTY.md](THIRD_PARTY.md): uso no comercial.

## Compilar

Hace falta LLVM 18 (`clang` y `ld.lld`), `curl` y `unzip`.

```sh
LLVM_BIN=/ruta/a/llvm/bin ./build.sh
```

`tools/btprueba.c` comprueba si la PS4 puede manejar tu adaptador antes de nada.
