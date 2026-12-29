#!/bin/sh
# needs: apt install gcc-mingw-w64-i686
i686-w64-mingw32-gcc -c -O2 -Wall -Wextra -mgeneral-regs-only -mpreferred-stack-boundary=2 -fomit-frame-pointer \
  -DDLL -o fastmath_dll.o fastmath.c &&
i686-w64-mingw32-gcc -c -O2 -Wall -Wextra -msse2 -mfpmath=sse -mstackrealign -DDLL -o trees_dll.o trees.c &&
i686-w64-mingw32-gcc -c -O2 -Wall -Wextra -msse2 -mfpmath=sse -mstackrealign -DDLL -o entity_dll.o entity.c &&
i686-w64-mingw32-gcc -c -O2 -Wall -Wextra -msse2 -mfpmath=sse -mstackrealign -DDLL -o draw_dll.o draw.c &&
i686-w64-mingw32-gcc -c -O2 -Wall -Wextra -msse2 -mfpmath=sse -mstackrealign -DDLL -o treedraw_dll.o treedraw.c &&
i686-w64-mingw32-gcc -O2 -Wall -Wextra -Wno-cast-function-type -msse2 -mfpmath=sse -mstackrealign \
  -shared -static -static-libgcc -s -o d3d9.dll d3d9.c fastmath_dll.o trees_dll.o entity_dll.o draw_dll.o treedraw_dll.o d3d9.def
