"""Level and tone check for a recorded WAV: per-half-second RMS and the level at a target
frequency (Goertzel), per channel.  usage: analyze_wav.py FILE [HZ]"""
import math, struct, sys, wave

def goertzel(x, rate, hz):
    w = 2 * math.pi * hz / rate
    c = 2 * math.cos(w); s0 = s1 = s2 = 0.0
    for v in x:
        s0 = v + c * s1 - s2; s2 = s1; s1 = s0
    p = s1 * s1 + s2 * s2 - c * s1 * s2
    return math.sqrt(max(p, 0)) * 2 / max(len(x), 1)     # amplitude of that sinusoid

def db(a):
    return 20 * math.log10(a / 32768) if a > 0 else -120.0

f = wave.open(sys.argv[1], 'rb'); hz = float(sys.argv[2]) if len(sys.argv) > 2 else 1000.0
ch, rate, n, width = f.getnchannels(), f.getframerate(), f.getnframes(), f.getsampwidth()
raw = f.readframes(n)
fmt = {2: 'h', 4: 'i'}[width]
data = struct.unpack('<%d%s' % (len(raw) // width, fmt), raw)
scale = 1 if width == 2 else 65536
print('%s: %d ch, %d Hz, %.2f s, %d-bit' % (sys.argv[1], ch, rate, n / rate, width * 8))
step = rate // 2
for c in range(ch):
    x = [v / scale for v in data[c::ch]]
    print(' ch%d  t(s)   rms dBFS   %.0f Hz dBFS   other dBFS' % (c, hz))
    for i in range(0, len(x) - step + 1, step):
        seg = x[i:i + step]; m = sum(seg) / len(seg); seg = [v - m for v in seg]
        rms = math.sqrt(sum(v * v for v in seg) / len(seg))
        t = goertzel(seg, rate, hz)
        rest = math.sqrt(max(rms * rms - t * t / 2, 0))
        print('      %4.1f   %7.1f     %7.1f       %7.1f' % (i / rate, db(rms), db(t / math.sqrt(2)), db(rest)))
