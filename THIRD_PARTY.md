# Código de terceros

| Qué | Dónde | Licencia |
|---|---|---|
| [Control4Free](https://github.com/MoHadiShibli/Control4Free) (mando virtual) | `c4f/` | GPL-3.0 |
| [SplashDown](https://github.com/seregonwar/SplashDown), del que procede `vda.c` | `c4f/vda.c` | GPL-3.0 |
| [BTstack](https://github.com/bluekitchen/btstack) (Bluetooth) | se descarga al compilar; incluido en el `.elf` | BlueKitchen, **solo uso no comercial** |
| [micro-ecc](https://github.com/kmackay/micro-ecc), rijndael | dentro de BTstack; incluidos en el `.elf` | BSD / dominio público |
| [ps4-payload-sdk](https://github.com/ps4-payload-dev/sdk) | se descarga al compilar | GPL-3.0 y otras |

## Aviso sobre las licencias

La GPL-3.0 no admite restricciones añadidas como "solo uso no comercial", que
BTstack sí impone. Por eso el binario combinado no es compatible con la GPL en
sentido estricto. Este proyecto es personal y sin ánimo de lucro. Si eres autor
de alguno de estos componentes y quieres que se retire, abre una incidencia.

## Aviso de BTstack

```

Copyright (C) 2009 BlueKitchen GmbH
All rights reserved 

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions
are met:

1. Redistributions of source code must retain the above copyright
   notice, this list of conditions and the following disclaimer.

2. Redistributions in binary form must reproduce the above copyright
   notice, this list of conditions and the following disclaimer in the
   documentation and/or other materials provided with the distribution.

3. Neither the name of the copyright holders nor the names of
   contributors may be used to endorse or promote products derived
   from this software without specific prior written permission.

4. Any redistribution, use, or modification is done solely for
   personal benefit and not for any commercial purpose or for
   monetary gain.

THIS SOFTWARE IS PROVIDED BY BLUEKITCHEN GMBH AND CONTRIBUTORS
``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS
FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL BLUEKITCHEN 
GMBH OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT,
INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING,
BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS
OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED
AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF
THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
SUCH DAMAGE.

Please inquire about commercial licensing options at 
contact@bluekitchen-gmbh.com
```
