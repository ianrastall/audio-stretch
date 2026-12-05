# Usage: python -I tools/make-test-corpus.py corpus-180s.wav
# Writes a reproducible 180 s, 44.1 kHz, 16-bit stereo test signal: a chord with vibrato,
# a percussive click track at 120 BPM and low-level noise.
import array, math, random, sys, wave
rate, seconds = 44100, 180
random.seed(1)
data = array.array('h')
two_pi = 2 * math.pi
freqs = (220.0, 277.18, 329.63, 440.0)
for n in range(rate * seconds):
    t = n / rate
    vib = 1 + 0.003 * math.sin(two_pi * 5 * t)
    tone = sum(math.sin(two_pi * f * vib * t) for f in freqs) * 0.12
    beat = t % 0.5
    click = math.exp(-beat * 60) * math.sin(two_pi * 1800 * beat) * 0.4
    left = tone + click + random.uniform(-0.01, 0.01)
    right = tone * 0.8 + click * 0.6 + random.uniform(-0.01, 0.01)
    data.append(int(max(-1, min(1, left)) * 32767))
    data.append(int(max(-1, min(1, right)) * 32767))
with wave.open(sys.argv[1], 'wb') as w:
    w.setnchannels(2); w.setsampwidth(2); w.setframerate(rate); w.writeframes(data.tobytes())
