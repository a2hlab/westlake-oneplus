#!/bin/sh
# Run a test program on the phone against the new GPU stack: drop the
# software-rendering environment that init gives every process, and put the
# directory with the GPU libraries first in the library search path.
#   sh gpu-env.sh ./egl_offscreen --libs /data/local/tmp/gpu/lib ...
# GPU_LIBS=/data/local/tmp/gpu/impl selects the directory that holds the same
# libraries under the names the system EGL wrapper loads (libEGL_impl.so, ...).
exec env -u LIBGL_ALWAYS_SOFTWARE -u GALLIUM_DRIVER -u MESA_LOADER_DRIVER_OVERRIDE \
    -u LP_NUM_THREADS -u LIBGL_DRIVERS_PATH \
    LD_LIBRARY_PATH="${GPU_LIBS:-/data/local/tmp/gpu/lib}" "$@"
