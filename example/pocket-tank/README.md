# pocket-tank 🐟

**A tiny language model keeps a fish tank alive on an $8 chip.**

A 14-million-parameter transformer, distilled from a 26-billion-parameter
teacher, runs entirely on an ESP32-S3 microcontroller and makes every
high-level decision for a small aquarium of virtual fish: when to eat,
explore, socialize, rest or play. No network. No cloud. The whole brain is a
7.56 MB file read straight from flash, and the tank lives on a little AMOLED
you can hold in one hand. (The chip is about $8; a board with the screen and
battery is about $35.)

<img src="docs/media/hero-tank.png" width="448" alt="A Pocket Tank: five fish, two of them paragons, with a volcano, a castle, a coral, a crab, an octopus, a seahorse and a snail">

**[Install](https://pocketank.com/install/)** ·
**[Manual](https://pocketank.com/manual/)** ·
**[Updates](https://pocketank.com/updates/)** ·
**[Help](https://pocketank.com/help/)** ·
**[Discord](https://pocketank.com/discord)** ·
**[Video](https://youtu.be/C2z7x47xxdM)**

The fish aren't scripted. Each one periodically describes its situation to
the model as a single line of text (hunger, energy, who's nearby, its own
personality) and the model completes the line with a goal and an urgency. A
reflex layer turns that goal into motion every frame. When the model isn't
sure, the fish visibly *hesitates*.

```
zone 2 hunger 7 energy 5 stress 2 curiosity 8 bold 4 social 6 stage adult
trust 6 bored 3 food near 12 friend mid 3 bubble mid 10 reef far 7
wall clear last explore time day  ->  seek_food urgency 8
```

This repo is the complete project: the trained model, the distillation
pipeline that made it, a PC simulator, and the firmware. The current release
is **v0.4.4** (alpha).

**Just want a tank?** Get one of the boards below, open the
[install page](https://pocketank.com/install/) in Chrome or Edge, and click
Install. No toolchain needed, and after that the tank updates itself over
Wi-Fi. Everything a keeper can do is in the
[manual](https://pocketank.com/manual/).

## Contents

- [The boards](#the-boards)
- [The numbers](#the-numbers)
- [How it's put together](#how-its-put-together)
- [What the fish do](#what-the-fish-do)
- [The living tank](#the-living-tank)
- [Try it: PC simulator](#try-it-pc-simulator)
- [Build it for real hardware](#build-it-for-real-hardware)
- [Train your own](#train-your-own)
- [Layout](#layout)
- [Documentation](#documentation)
- [License](#license)

## The boards

Four Waveshare boards, all ESP32-S3 with 8 MB PSRAM, an AMOLED, touch, a
motion sensor and a battery. Same fish, same shop, same saves on all four.

| The 1.8 | The pendant | The watch | The square |
|:---:|:---:|:---:|:---:|
| <img src="docs/media/board-amoled18.webp" width="200" alt="The Waveshare 1.8-inch board: a black rectangle with rounded corners"> | <img src="docs/media/board-round175c.webp" width="200" alt="The Waveshare 1.75C board: a round screen in a silver ring"> | <img src="docs/media/board-watch206.webp" width="200" alt="The Waveshare 2.06-inch watch on its strap"> | <img src="docs/media/board-amoled216.webp" width="200" alt="The Waveshare 2.16-inch board: a square screen in a white case"> |

![The same tank on the 1.8, the pendant, the watch and the square](docs/media/sim-four-boards.png)

Builds for two big screens (the Waveshare ESP32-P4 10.1 and the M5Stack
Tab5) are in the tree and still in progress; they are not on the install
page yet.

## The numbers

| | Teacher | Student (what ships) |
|---|---|---|
| Model | gemma4:26b | pocket-tank 14.3M (dim 384, 8 layers, 8 heads) |
| Parameters | ~26,000,000,000 | 14,300,000, about 1,818× fewer |
| Size | ~18 GB (Q4_K_M) | 57 MB fp32 → **7.56 MB 4-bit** |
| Vocabulary | ~262K tokens | **54 tokens** (a closed schema lexicon) |
| Runs on | A desktop GPU | ESP32-S3, from flash, no network |
| Agreement | | 72% picks the teacher's goal (the teacher agrees with *itself* 82%) |

On a real board a decision takes about 4 seconds, with the tank rendering at
over 20 frames per second alongside it on the other core. Trained on 51,613
teacher-labeled situations. Every measured number, learning curve, and the
methodology: [docs/stats.md](docs/stats.md).

## How it's put together

Three layers, strictly separated, all in `common/` and compiled unchanged
into both the simulator and the firmware:

- **Reflex layer** (`tank.c`). Physics, steering, schooling, touch, feeding,
  the hunger economy, plants and algae. Runs every frame and never blocks on
  the model.
- **LLM advisor** (`llm/`). A llama2.c-style 4-bit inference engine, a
  word-level tokenizer, and one shared state encoder. Fish are re-asked only
  when their situation meaningfully changes, so a full tank (five fish and
  two visitors) shares one brain without anyone starving for a turn. The
  model runs on the second core with SIMD dot products; the weights are
  memory-mapped from flash and never copied.
- **Progression** (`progression.c`). The long game: growth, births, trait
  drift, badges, sand dollars, persistence. Everything survives a power cut.

One deliberate rule: **the model owns its decisions.** There are no fallback
heuristics second-guessing it. If the model picks a goal, the fish commits.
Uncertainty shows up as visible hesitation, not a silent override.

## What the fish do

Seven goals: `seek_food`, `follow_friend`, `inspect_reef`, `visit_bubbles`,
`explore`, `rest`, `dart_play`. Each fish has five drives (hunger, energy,
stress, curiosity, boredom), three personality traits (bold, sociable,
lazy), a trust score toward you, and a life stage. All of it is in the state
line, so a bold fish and a shy one answer the same situation differently,
and the model was taught by example rather than by rules.

Boredom keeps the tank moving: a fish that has been at one pastime for about
a minute goes stale and moves on. The model samples its own distribution
instead of always taking the top answer, which keeps the variety the teacher
had and costs nothing on survival (a starving fish still picks `seek_food`
at least 89% of the time across every personality). The schema is in
[model/schema.md](model/schema.md).

## The living tank

A new tank starts with two fry that you design and name. Feed them and they
grow up over days, come to trust your finger, and raise families whose looks
are inherited from both parents. Grass grows and algae films the glass, so
there is something to trim and wipe. Caring for the tank earns sand dollars,
and the shop spends them on plants, decorations, backgrounds and critters
(a snail, shrimp, a crab, a seahorse, an octopus). Put two tanks side by
side and the fish visit each other over a direct radio link.

None of it is scripted, and all of it is saved.

![The shop](docs/media/sim-shop.png)
![A new fry's family page: what it inherited](docs/media/sim-birth-family.png)

**The full tour is the [manual](https://pocketank.com/manual/)**, and what
changed in each release is on the
[updates page](https://pocketank.com/updates/).

## Try it: PC simulator

The simulator runs the exact same `common/` code in an SDL3 window, with
the shipped model as the brain. Needs SDL3:

```bash
git clone https://github.com/mediacutlet/pocket-tank.git
cd pocket-tank
brew install sdl3 pkgconf   # macOS; apt install pkg-config libsdl3-dev on Linux (Ubuntu 25.04 or later)
cd sim && make && ./fishsim
```

The Makefile builds for your machine's own architecture (Apple Silicon on a
current Mac). The mouse is your finger.
Keys, flags and the headless self-tests (`make check`) are in
[sim/README.md](sim/README.md).

## Build it for real hardware

This working copy is configured for the Matouch 4-inch Makerfabs ESP32-S3
board (ST7701 RGB, 480×480). Follow the dedicated [build and flashing guide](docs/board-matouch-4.md)
with ESP-IDF v5.4.x:

```bash
. ~/esp/esp-idf/export.sh
cd firmware
idf.py -B build-makerfabs -DSDKCONFIG=build-makerfabs/sdkconfig "-DSDKCONFIG_DEFAULTS=sdkconfig.defaults" build
idf.py -B build-makerfabs -p /dev/cu.usbmodem* flash
```

The Matouch 4 display, touch, and pin defaults are in `sdkconfig.defaults`
and `firmware/main/board_pins.h`. The model lives in its own raw partition
and needs a separate write on first setup.

The simulator and shared game code remain available for development. The
other board notes in [docs/BOARDS.md](docs/BOARDS.md) are reference material;
this working copy no longer includes their firmware build profiles.

## Train your own

The whole distillation pipeline is here. `model/gen_traces.py` runs the
headless tank against any Ollama-served teacher and logs state→goal pairs;
`train_tokenizer.py`, `train.py` and `export_q4.py` take it from JSONL to a
flashable 4-bit binary; `eval.py` measures agreement with the teacher on
fresh situations. It builds on a clone of
[karpathy/llama2.c](https://github.com/karpathy/llama2.c) in
`model/llama2.c/`.

Step-by-step commands: [docs/pipeline.md](docs/pipeline.md). Two things the
project learned the hard way, both in [docs/stats.md](docs/stats.md): the
teacher prompt is the DNA of the whole dataset (one sentence moved a goal
from 45% of labels to 14%), and a seven-minute prompt check before an
overnight run is always worth it.

## Layout

- `common/`: everything shared verbatim by the simulator and the firmware
  (the reflex layer, the renderer, progression, the tank link, `llm/`)
- `sim/`: the PC simulator and the self-tests
- `firmware/`: the ESP-IDF app, with the display, touch, battery, motion,
  clock, audio and radio ports for each board
- `model/`: the schema, trace generation, training, evaluation and the
  4-bit export
- `installer/`: the browser installer page
- `tools/`: build helpers (icons, sounds, installer, release manifest,
  touch calibration)
- `assets/`: pixel-art sources and sound cues

## Documentation

**The model**
- [docs/stats.md](docs/stats.md): every measured number, dated
- [docs/pipeline.md](docs/pipeline.md): teacher to flashable binary
- [model/schema.md](model/schema.md): the state encoding and goal output
- [docs/retrain-v3.md](docs/retrain-v3.md),
  [docs/retrain-v4.md](docs/retrain-v4.md),
  [docs/retrain-next.md](docs/retrain-next.md): the retrain runbooks

**The tank**
- [docs/progression.md](docs/progression.md): the progression contract
  (growth, hunger, trust, upkeep, sleep, breeding), with the evidence in
  [docs/progression-next.md](docs/progression-next.md)
- [docs/genetics-0.4.md](docs/genetics-0.4.md): bodies, fins, markings and
  heredity
- [docs/tank-link-0.4.md](docs/tank-link-0.4.md): tanks side by side
- [docs/swim-depth.md](docs/swim-depth.md),
  [docs/render-stack.md](docs/render-stack.md),
  [docs/decoration-shelf.md](docs/decoration-shelf.md): what draws in front
  of what, and the shelf
- [docs/AUDIO.md](docs/AUDIO.md): the sound design

**The hardware**
- [docs/BOARDS.md](docs/BOARDS.md): what the boards share and where they
  differ, with each board's own notes linked from it
- [docs/bringup.md](docs/bringup.md): the bring-up checklist
- [docs/DEVICE.md](docs/DEVICE.md): the flash rule
- [docs/OTA.md](docs/OTA.md): updates over Wi-Fi
- [docs/memory_budget.md](docs/memory_budget.md): flash, PSRAM and SRAM
- [docs/PORTS.md](docs/PORTS.md): community ports to other boards

## License

Pocket Tank is free. Use it, change it, build it on your own board and share
it, for any noncommercial purpose. That covers keepers, hobbyists, schools
and clubs.

Selling it, or selling anything built on it (flashed boards, kits, a
crowdfunding campaign), needs written permission first:
strato@pocketank.com. Just ask.

The terms are the [PolyForm Noncommercial License 1.0.0](LICENSE). Versions up
to v0.3.9.2 were released under MIT and stay under it; see [NOTICE](NOTICE).
`model/llama2.c/` is cloned separately and carries its own MIT license.

Want to send a pull request? Read [CONTRIBUTING.md](CONTRIBUTING.md) first.
