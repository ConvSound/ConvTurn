# Audio credits and processing

All six WAV files in this directory are distributed under the
[Creative Commons Attribution 4.0 International license (CC BY 4.0)](https://creativecommons.org/licenses/by/4.0/),
separately from the code. Retain appropriate credit, link to the license
and indicate changes when sharing the recordings or your adaptations.

## Recordings

The readings are from [LibriSpeech, OpenSLR SLR12](https://www.openslr.org/12/),
compiled by Vassil Panayotov, Guoguo Chen, Daniel Povey and Sanjeev Khudanpur
from LibriVox audiobooks. The excerpts and individual license records were
obtained via [librosa's audio collection](https://librosa.org/data/audio/).

| Files | Work and reader | Source and license record |
| --- | --- | --- |
| `male.wav`, `male-plus1.wav`, `male-auto.wav` | *The Age of Chivalry*, Chapter 18: Perceval, read by Anders Lankford | [3436-172162-0000 audio](https://librosa.org/data/audio/3436-172162-0000.hq.ogg) · [credit and license](https://librosa.org/data/audio/3436-172162-0000.txt) |
| `female.wav`, `female-plus1.wav`, `female-auto.wav` | *Sense and Sensibility*, Chapter 18, by Jane Austen, read by Heather Barnett | [198-209-0000 audio](https://librosa.org/data/audio/198-209-0000.hq.ogg) · [credit and license](https://librosa.org/data/audio/198-209-0000.txt) |

## Changes by Zeng Cheng, 2026

- Inputs: decoded each complete mono Ogg excerpt at 16 kHz, resampled to
  48 kHz with FFmpeg and encoded as 16-bit PCM WAV. No trimming or added
  gain. Upsampling does not recover spectrum above the original 8 kHz Nyquist.
- `-plus1`: ConvTurn fixed shift of +1 semitone.
- `-auto`: ConvTurn chromatic correction with full strength and an 80 ms
  smoothing time. Both renders start from the same input, not each other.
  The signals were rounded to PCM16 without clipping or loudness matching.

To reproduce a dry conversion from the linked file, substitute the source
and destination names below. For processed outputs, see [render.py](../render.py).

```sh
ffmpeg -i 3436-172162-0000.hq.ogg -map_metadata -1 -ar 48000 -c:a pcm_s16le male.wav
```

These are voice processing demonstrations, not endorsements by the readers,
corpus creators, LibriVox or librosa.
