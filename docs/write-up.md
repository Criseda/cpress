# How cpress works

> The key to compression is to understand the data you want to compress.
>
> Matt Mahoney, *Data Compression Explained*, section 1.5 [[1]](#references)

cpress makes files smaller and gives back exactly the bytes it was given:
it is a *lossless* compressor. It is written from scratch in C++20, with no
dependencies, and it was built in stages, each ending in a measured number.
This document explains it from the bottom up: what each part does, why it
is there, and how much smaller it makes a file. It ends with where cpress
sits among other compressors, and why it is not built on a large language
model.

**How to read this.** It assumes programming and no knowledge of
compression. Each idea is explained in plain words first, then given the
name it has in the field, in bold, so a reader who knows the field can
skim for the names. [The design on one page](#the-design-on-one-page) is
enough to follow any later section, and
[the words used](#words-used-in-this-document), at the end, are there for
a reader who starts in the middle. Each design that shipped is a *codec*
with a name, `order0`, `mix6`, `mix9`, `itch`, `words`, `words2`,
`words3`, `words4` and `words5`, and an archive records which codec made
it.

The project has two results, and the second is the sentence above.

- **Text.** `enwik8`, the first 100 MB of English Wikipedia, is the file
  text compressors are most often compared on. cpress makes it
  17,880,631 bytes, under a fifth of its size: each byte of the input
  costs 1.430 bits of archive on average, where it took 8. On `enwik9`,
  the first gigabyte, it makes 143,070,644, which with its decompressor
  zipped would place 38th of the 238 programs in the Large Text
  Compression Benchmark's table of 17 November 2026, faster both ways than
  the program above it. `words5` makes it 143,931,048 in a quarter of the
  memory: 38th as well, smaller than the program below it in less memory
  than it, and on all three of that table's frontiers; a newer entry has
  since taken the two for time ([section 8](#8-where-cpress-sits)). Its
  first design at that level, `mix9`, made `enwik8` 19,687,838 bytes, 0.3%
  smaller than lpaq1, the well-known program of the same kind it follows
  [[2]](#references).
- **Market data.** A whole day of NASDAQ's TotalView-ITCH feed, the
  record of every order placed, changed and taken off one exchange, is
  8.25 GB in 268,744,780 messages. cpress makes it 3.884 bytes a
  message. That is 36% smaller than the strongest baseline tried: every
  field split into a column of its own, and each column compressed by
  whichever of zstd, xz and cpress's own `mix9` makes it smallest. With
  zstd alone, a widely used general-purpose compressor, the columns are
  what a careful engineer gets without a model: `itch` is 52% smaller
  than that, and 51% on a second day, not looked at while designing.

The two results share an engine. The same coder, the same tables, the
same mixer, all explained below, turn text and market data into bits.
What differs is what the model knows. Given the feed as bytes, the text
design makes 8.12 bytes of each ITCH message; given the orders the
messages describe, the same engine makes 3.93.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="figures/understanding-dark.svg">
  <img alt="Bytes per ITCH message: cpress itch 3.93; the strong baseline 6.08; the fair baseline 8.04; cpress mix9 8.12; xz 9.20; zstd 10.15 and 10.21; gzip 12.84." src="figures/understanding-light.svg">
</picture>

*The first 30,000,000 messages of 30 December 2019, the slice every
program here was run on. Over the whole day `itch` makes 3.884.*

Every number in this document has a record: the
[appendix](#appendix-the-measurements) says which commit made it, on what
machine, and how. Every number about another program cites its source.

## Contents

- [The design on one page](#the-design-on-one-page)
1. [Compression is prediction](#1-compression-is-prediction)
2. [Many guesses, one answer](#2-many-guesses-one-answer)
3. [Remembering more than a count](#3-remembering-more-than-a-count)
4. [Waiting for memory](#4-waiting-for-memory)
5. [Understanding the data](#5-understanding-the-data)
6. [Understanding words](#6-understanding-words)
7. [How `words5` works](#7-how-words5-works)
8. [Where cpress sits](#8-where-cpress-sits)
9. [Why it can be trusted](#9-why-it-can-be-trusted)
10. [What is left](#10-what-is-left)
- [Words used in this document](#words-used-in-this-document)
- [Appendix: the measurements](#appendix-the-measurements)
- [References](#references)

## The design on one page

Imagine reading a text one letter at a time and guessing each letter
before seeing it. After `compressio`, almost anyone would bet on `n`. A
good guess is cheap to write down and a bad one is expensive, so a
program that guesses well can store the text in far fewer bits than the
text has. That is the whole idea; the rest is how to guess well, fast.

cpress guesses one bit at a time, eight to a byte, and every bit goes
round the same loop:

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="figures/pipeline-dark.svg">
  <img alt="What came before feeds five models: the last byte, the last 2 to 7 bytes, the word so far, the word before, and the longest repeat. Each gives a probability that the next bit is a 1. A mixer weighs them into one, two adjusting maps correct it, and the coder pays for the bit that came. Then every part learns from that bit." src="figures/pipeline-light.svg">
</picture>

1. **What came before.** The compressor has read part of the file. The
   decompressor has rebuilt the same part. Both see the same history.
2. **Several guesses.** Small models each look at the history their own
   way: the last byte, the last few bytes, the word being spelled, the
   word before it, the last time these bytes appeared. Each gives a
   probability that the next bit is a 1.
3. **One guess.** A mixer combines them into one probability, trusting
   most the models that have lately been right in this kind of place.
   Small maps then correct it where it is known to be off: two in
   `mix9`, three in the default codec.
4. **Paying.** The coder writes the bit using about −log₂ *p* bits, where
   *p* is the probability the guess gave the bit that came: almost
   nothing when the guess was confident and right, a lot when it was
   confident and wrong.
5. **Learning.** Every model, the mixer and the maps are shown the true
   bit, and each adjusts. Nothing is learned in advance: every table
   starts empty, and everything cpress knows about a file it learns from
   that file, as it goes.

The decompressor runs the same loop. It has the same history and the same
code, so before each bit it computes the same probability, and from that
probability and what the coder wrote it reads the bit back. So the
archive holds no copy of the model: each side builds its own.

Sections 1 to 3 take these parts in turn. Section 4 is about speed.
Sections 5 and 6 give the model a better view of the data, which is where
the largest gains came from. Section 7 describes the default codec, part
by part, as it is now.

## 1. Compression is prediction

No compressor makes every file smaller. There are more files of a
thousand bytes than there are of fewer bytes, so some must stay the same
size or grow [[1]](#references). A compressor wins on files where some
things are more likely than others, and it wins by knowing which.

Claude Shannon showed in 1948 that an event of probability *p* can be
written in −log₂ *p* bits, and no fewer on average [[3]](#references).
A fair coin toss, *p* = ½, takes 1 bit; an event that happens nine times
in ten takes 0.15. So a compressor is two things: a **model**, which says
how likely each possibility is, and a **coder**, which charges for what
happens. As *Data Compression Explained* puts it, "Coding is a solved
problem. Modeling is provably not solvable" [[1]](#references). Most of
this document is about the model.

**The coder.** Think of the archive as one long binary fraction between
0 and 1. Before the first bit, any value is possible. The model's
probability splits that range in two, a part for a 1 and a part for a 0,
in proportion. The bit that came picks its part, and the next bit splits
that part again. At the end of the file a narrow range is left, as wide
as the probabilities of all the bits that came, multiplied together.
Naming a number inside a range of width *w* takes about −log₂ *w* bits,
which is the sum of −log₂ *p* over every bit. So the archive is as long
as the costs of its bits added up, to within a few bytes over a whole
file [[4]](#references).

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="figures/coder-dark.svg">
  <img alt="Three bits narrow the interval from 0 to 1. Bit 1, P(1) 0.8, is a 1 and costs 0.32 bits; bit 2, P(1) 0.9, is a 1 and costs 0.15; bit 3, P(1) 0.7, is a 0 and costs 1.74. What is left is 0.216 of the start, and −log2 0.216 is 2.21 bits, the sum of the costs." src="figures/coder-light.svg">
</picture>

This is a **binary arithmetic coder**. cpress's keeps the range as two
32-bit integers, `low` and `high`, after the coder of Mahoney's lpaq and
paq8 family. A 1 takes the lower part, a 0 the upper. Once the top byte
of `low` and `high` agree, no later bit can change it, so it is written
out and the range is scaled up by 256.

cpress predicts one bit at a time. Each byte is eight bits, most
significant first, and before each bit the model gives the probability
that it is a 1, as a whole number from 1 to 4095 out of 4096. The coder
then charges for the bit that came:

| The model said P(1) = | The bit was 1 | The bit was 0 |
|---|---|---|
| 0.5 | 1 bit | 1 bit |
| 0.9 | 0.15 bits | 3.3 bits |
| 0.999 | 0.0014 bits | 10 bits |

Confident and right is nearly free. Confident and wrong is expensive. A
better model is a smaller file, bit for bit.

The decompressor runs the same model on the bits it has decoded so far.
It sees the same probabilities in the same order, so it can run the coder
backwards. Nothing about the model is stored in the archive: both sides
build it as they go, from nothing. That puts one hard rule on the code.
The compressor and the decompressor must compute exactly the same
probability for every bit, on every machine, or the archive is garbage. So
the model uses no floating point anywhere; every probability and weight is
a fixed-point integer (section 9).

**The same idea as a language model.** A large language model is trained
to predict the next piece of text, and its training lowers the average of
−log *p* over the text it is shown: the cost the coder charges, in
another unit. So any such model, put in front of an arithmetic coder, is
a compressor, and a better predictor makes a smaller file. cpress differs
in what does the predicting: many small models that learn from the file
itself, in place of one large network trained in advance. Section 8 says
why that matters.

**The simplest model** looks at nothing before the current byte. It
predicts each bit from the bits of the same byte already coded, so the
first bit of every byte is predicted from nothing, the second from the
first, and so on. What a model looks at is its **context**; this one has
length zero, so it is the **order-0** model. It has 255 contexts, one for
each run of 0 to 7 bits a byte can start with, each holding a probability
that moves 1/32 of the way towards every bit it sees: 512 bytes of model,
which learns how common each byte value is. On `enwik8` it makes
61,263,585 bytes, 4.90 bits a byte. Knowing only that `e` is common and
`}` is rare saves 39%.

## 2. Many guesses, one answer

The order-0 model knows which letters are common. It does not know that
after `compressio` comes `n`. For that a model must look back: a model
whose context is the last *n* bytes is an **order-*n*** model. It
predicts the next bit from what followed those *n* bytes the last times
they occurred.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="figures/contexts-dark.svg">
  <img alt="The text 'of data compressio' with the next byte unknown. The last byte, o, is followed by almost any letter; the last 3 bytes, sio, are nearly always followed by n; the last 6 bytes, ressio, are followed by n every time." src="figures/contexts-light.svg">
</picture>

Contexts of different lengths are good at different things. A short
context has been seen often, so its statistics are reliable, but it says
little. A long context says a lot when it has been seen at all, and often
it has not. Stage 2 runs six of them, orders 1 to 6, and has each predict
every bit.

**Tables.** Each model must remember, for every context it meets, what
followed it. There are far too many contexts of six bytes to give each a
place of its own, so each context is turned into a number by a **hash
function**, and the number picks a **slot** in a table of fixed size. Two
contexts that land on one slot share it, and each sees the other's bits
as noise. A slot holds the predictions for half a byte, a **nibble**: the
fifteen points at which a decision is made about one of its four bits,
one for the first bit, two for the second, four for the third and eight
for the fourth. So a table is looked up twice a byte, not eight times,
and the four bits of a nibble share one trip to memory. Each point holds
a **counter**, a probability that adapts fast while it has seen little and
slowly once it has seen a lot.

**Mixing.** Six predictions of one bit have to become one. Averaging them
throws information away: one model that is sure, at 0.999, averaged with
five that know nothing, at 0.5, gives 0.58. The fix is to measure each
prediction as evidence rather than as a probability. The **stretch** of a
probability, ln(*p* / (1 − *p*)), does that. One half stretches to 0, no
evidence either way; 0.9 to 2.2; 0.999 to 6.9. Near certainty a small
step in probability is a large step in evidence, which is what lets one
sure model outweigh five unsure ones.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="figures/stretch-dark.svg">
  <img alt="The curve of stretch(p) = ln(p / (1 - p)) for p from 0 to 1: 0.1 stretches to -2.2, 0.5 to 0, 0.9 to 2.2 and 0.999 to 6.9." src="figures/stretch-light.svg">
</picture>

Evidence from separate sources adds. So the **mixer** multiplies each
stretched prediction by a weight, adds them up, and turns the sum back
into a probability with **squash**, the inverse of stretch:

    p = squash(Σ wᵢ · stretch(pᵢ))

The weights are learned while compressing. After each bit, each weight
moves in proportion to its input and to the error of the mix:

    wᵢ += rate · stretch(pᵢ) · (bit − p)

An input that argued for the bit that came gains weight; one that argued
against it loses weight. This is one step of gradient descent on the cost
of coding the bit, −log *p*. In the terms of machine learning, the mixer
is a single neuron, logistic regression, trained online on the same loss
a language model is trained on. Mixing in this domain came from Mahoney's
PAQ7; training the weights on coding cost goes back to PAQ6
[[5]](#references) [[1]](#references).

**Weight sets.** Which model deserves trust changes from byte to byte.
After a space, the long contexts know little; in the middle of a word,
they know a lot. So the mixer keeps 256 **weight sets**, one for each
value of the previous byte, and for each bit uses and trains only the set
the previous byte picks.

`stretch` and `squash` are tables computed at compile time by integer
arithmetic, so every compiler builds the same ones.

On `enwik8` stage 2 makes 22,527,170 bytes, 1.80 bits a byte: 63% smaller
than order 0. Each choice was measured by building the codec with it
changed:

| Stage 2, `mix6` | Bytes | Change |
|---|---|---|
| **As shipped:** six orders, 256 weight sets, 640 MiB of tables | **22,527,170** | |
| One weight set in place of 256 | 22,864,484 | +1.5% |
| A quarter of the memory: tables of 2^20 slots in place of 2^22 | 23,459,891 | +4.1% |

Memory is worth more than cleverness here: every slot two contexts share
is a slot where each sees the other's bits as noise.

## 3. Remembering more than a count

Stage 3 brings cpress to the class of lpaq1, Matt Mahoney's small and fast
context mixer of 2007 [[2]](#references). It changes what a context
remembers, and adds three models whose context is not the last few bytes.

**Bit histories.** A stage 2 counter says what the bits in its context
averaged to. It does not say how much evidence the average rests on, or
whether the bits just changed their mind. Stage 3 keeps a short summary
of the history instead: roughly how many 0s and how many 1s the context
has seen, packed into one byte, with the count of the other bit roughly
halved whenever a bit arrives. A context that changes its behaviour is
believed again within a few bits. The summary is a **bit-history
state**. What a state means is learned, not fixed: beside each table a
small second table, a **state map**, learns how often a 1 followed each
state. The same state can mean different things in different tables:
three 1s and no 0s is strong evidence after six bytes of context and weak
evidence after one. There are 181 states, generated from the rule at
compile time.

**Checked slots.** A slot now also stores 8 bits of its context's hash, a
**check**, and four slots share a 64-byte **bucket**: one cache line, the
unit in which the processor fetches memory. A context takes the slot
whose check matches, or clears the one that has learned least. Two
contexts that meet in a bucket are told apart 255 times in 256, where
stage 2 let them share.

**The match model.** Repeats in real data can be thousands of bytes long:
a template, a quoted line, a reference. The match model finds the last
place the last seven bytes occurred, and predicts that the byte which
followed them then follows them now. The longer a match has run, the more
it is believed.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="figures/match-dark.svg">
  <img alt="Earlier in the file: 'is a lossless data compression algorithm'. Now: 'uses lossless data compression' and the next byte unknown. The last 26 bytes match, so the guess is the byte that followed them before, a." src="figures/match-light.svg">
</picture>

**Word contexts.** A context of fixed length straddles words badly: the
last six bytes of `the cat` are half one word and all of another. Two
more models take as their context the current word as it is being
spelled, and the word before it, whatever their lengths.

**APMs.** The mixer's output is right on average and off in particular
places. An **adaptive probability map** learns the correction, a
technique Mahoney calls *secondary symbol estimation*
[[1]](#references): for each context, a curve from the probability that
comes in to the probability that goes out, stored as 33 points and
learned like everything else. Two of them refine the mix, one in the
context of the bits of the current byte, one in those and the previous
byte.

The mixer now has nine inputs, and 1,024 weight sets: the previous byte
and how long the match has run.

On `enwik8` stage 3 makes **19,687,838 bytes, 1.575 bits a byte**, 12.6%
smaller than stage 2, in 980 MiB. lpaq1 at its largest setting makes
19,755,948 [[2]](#references). What each part is worth, from the
prototype the stage was designed with, which made the same predictions as
the shipped codec (its sizes are ideal code lengths, the sum of −log₂ *p*
over every bit; the archive adds 30 bytes):

| Stage 3, `mix9` | Bytes | Change |
|---|---|---|
| **The design** | **19,687,808** | |
| Without the word contexts | 20,364,822 | +3.4% |
| Without bit histories or checks: stage 2's tables | 20,358,042 | +3.4% |
| Without the match model (weight sets by the previous byte alone) | 20,323,201 | +3.2% |
| Without the word before the current one | 20,011,685 | +1.6% |
| Without the APMs | 19,909,285 | +1.1% |
| Weight sets by the previous byte alone | 19,911,256 | +1.1% |
| Half the memory, 524 MiB (built and measured as shipped) | 19,849,694 | +0.8% |

Every part earns its place, and no one part is the design. The price is
time: `mix9` takes about twice as long per byte as `mix6`.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="figures/stages-dark.svg">
  <img alt="enwik8 after each stage: 100 MB as it is; order0 61.3 MB; mix6 22.5 MB; mix9 19.7 MB." src="figures/stages-light.svg">
</picture>

## 4. Waiting for memory

A processor does not read main memory directly. It reads through
**caches**, small fast memories that keep what was used recently. A read
the caches can answer is quick; a read that has to go to main memory takes
many times longer, and the work that needs it waits.

Every byte `mix9` codes reads sixteen buckets, two in each of eight
history tables, and an entry of the match model, at places that depend on
the bytes just seen. The tables are 980 MiB, far larger than the
processor's caches, so most of those reads go to main memory, and the
processor waits.

How long it waits can be measured without hardware counters. Build the
same model with tables small enough to fit in the caches, and the
difference in time is the waiting. At `v0.3`, compressing with the full
tables took 231 ns a byte more than with tables that fit: about a third
of the time.

Stage 4 took most of that away and kept the archive the same, byte for
byte: codec 3 was frozen, and its output with it.

- **Large pages.** The processor translates every address a program
  uses into a place in physical memory, and keeps recent translations in
  a small cache of their own. With the usual 4 KiB pages, 980 MiB is
  about 250,000 pages, far more than that cache holds, so many reads also
  wait for the translation to be looked up. With 2 MiB pages it is 490.
- **Looking ahead.** The compressor has the whole input. While it codes
  one byte, it already knows the next, so it computes the buckets the next
  byte will need and asks for them a byte early: a **prefetch**.
- **Guessing ahead.** The decompressor does not know the next byte; that
  is what it is decoding. But while the match model is running, it has a
  guess, and the decompressor fetches for the guess. A wrong guess costs a
  little memory traffic and never a prediction: a fetch changes nothing
  the model reads.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="figures/prefetch-dark.svg">
  <img alt="Two timelines, not to scale. Fetching when needed, each byte waits for memory and then is coded. Fetching a byte early, the entries for the next byte are fetched while this one is coded, so the waits overlap the work and the same three bytes finish sooner." src="figures/prefetch-light.svg">
</picture>

| Added to `v0.3`'s model; Linux | Compress | Decompress |
|---|---|---|
| Large pages | −11.2% | −9.7% |
| Looking and guessing ahead, on small pages | −18.4% | −1.4% |
| Large pages and looking ahead | −34.0% | −10.5% |
| **All three: stage 4** | **−34.6%** | **−18.2%** |

The decompressor's guess is worth 8.6% once the tables are on large
pages, and almost nothing without them.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="figures/memory-dark.svg">
  <img alt="Nanoseconds per byte of mix9 on enwik8, v0.3 against stage 4. Compressing: level 23, 695.8 to 472.6; level 16, 502.6 to 467.7; level 12, 464.6 to 453.4. Decompressing: level 23, 727.0 to 599.1; level 16, 545.3 to 534.2; level 12, 507.0 to 487.4." src="figures/memory-light.svg">
</picture>

After stage 4, compressing with the full tables takes 19 ns a byte more
than with tables that fit, 4%: compression is now bound by computation.
Decompressing still waits a fifth of its time, because the guess is only
as good as the match. Over the whole of `enwik8`, on the stage's own
benchmark, compression is 32% faster and decompression 18% faster on
Linux, and 40% and 23% on Windows.

**Fewer instructions, more time.** A processor can also do several sums
with one instruction: a **vector instruction** multiplies or adds eight
pairs of numbers at once. The mixer looks made for it. Every bit, it
multiplies 13 predictions by 13 weights and adds them up, then nudges
each of the 13 weights. Compilers turn loops like these into vector
instructions by themselves when they may use a newer processor's
instructions. So after `v1.5` the plan was to let them, and to change
nothing else (issue #38).

It ran fewer instructions and took longer. MSVC vectorised the weights'
update only once it worked on a copy: copy the 13 weights out, update
the copy, copy it back. Codec 9 then ran 5% fewer instructions and took
5% longer. GCC with the same copies took about a fifth longer.

The reason is a detail of how a processor writes. A number written to
memory takes a while to reach the cache. If the program reads it back
before then, the processor hands the read the number straight from the
pending write: **store forwarding**. That works when the read takes its
data from one write. It fails when one wide read needs several narrow
writes, such as eight weights read at once just after being written one
by one. The read then waits until the writes reach the cache, about a
dozen cycles. The copies did this twice each update:
- the vector loop read in one piece weights just written one by one;
- the copy back read in wide pieces what the loop had just written.

Those waits cost more than the vector instructions saved. The saving was
small anyway: 13 inputs make one vector of eight and five numbers done
one at a time. So cpress is still built for any processor of its kind.
One piece of the rewrite was kept. The clamp that holds each weight
within ±8 now returns its result rather than a reference to it, and
MSVC compiles that to fewer instructions: codec 9 runs about 3% faster.

Looking for those waits found two more in the code as it stood, both
under MSVC. The mixer keeps its inputs for the update, and it copied
them in wide pieces just after the model had written them one by one; it
now copies them one by one. And the function that works out the
tables' keys stayed a call, which wrote the keys out and had them read
straight back in wider pieces; it is now always inlined. Without those
waits codec 8 runs 4 to 6% faster under MSVC, and GCC's code is no
slower. The counts are in the appendix (stage 11).

## 5. Understanding the data

A day of the NASDAQ TotalView-ITCH 5.0 feed [[6]](#references) is every
event on the exchange's order book, in order: hundreds of millions of
small binary messages. An *add* puts an order on the book: so many shares
of one stock, to buy or to sell, at a price. Later messages *execute*,
*cancel*, *replace* or *delete* it. Each message has a type, a 16-bit
*locate* that names the stock, a tracking number and a timestamp in
nanoseconds since midnight, then the fields of its type. In a day file
each message is preceded by its length, and the 268,744,780 messages of 30
December 2019 average 30.7 bytes, length included.

A general-purpose compressor sees bytes. `xz -9` makes 9.26 bytes of each
message, and `mix9`, the text model, 8.12 on the first 30 million.

**The fair baseline** is what a careful engineer gets without a model.
Split every field of every message type into a column of its own, store
each column as it is or as differences, whichever is smaller, and
compress each with `zstd -19`. That makes 8.04 bytes a message over the
day. It is a real improvement on `zstd` over the whole file, at 10.28, and
almost exactly what `mix9` gets by itself.

**The strong baseline** gives the columns every advantage short of a model
of the feed: each is compressed by `zstd -19`, `xz -9` and `mix9`, the
smallest is counted, and the stock names that the locate already implies
are left out. That makes 6.074 bytes a message.

The ITCH codec does something else. It keeps the state the messages
describe, the book of live orders, and codes each field as its difference
from what that state says it should be.

**Naming an order.** An add gives its order a 64-bit reference number, and
every later message about the order carries that number and little else.
The number is close to incompressible. As a column, the reference of a
delete costs 23.6 bits. But a model that keeps the live orders can name
the order another way: *the fourth most recent live order in this stock*.
Most messages are about recent orders, so the place is a small number:
4.5 bits on average. And once the order is found, its stock, side,
shares and price are known: a delete has nothing left to say. Over the
day, a delete costs 3.65 bytes, of which most is its timestamp.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="figures/order-place-dark.svg">
  <img alt="A table of six live orders in one stock, most recent first. A delete as sent names its order by a 64-bit reference, 23.6 bits a delete as a column; as coded it names the order by its place in the table, place 4, 4.5 bits on average." src="figures/order-place-light.svg">
</picture>

**Naming a stock.** Trading comes in bursts, so the stock of a message
was very often seen a moment ago. The codec names it by its place in a
list of stocks in order of last use: about 6 bits, where the locate in the
context of the last two costs 9.

**Differences.** Timestamps never go backwards, so each is coded as the
gap since the last. Reference numbers come from a few counters, so a new
one is coded against its counter. A replacement price is coded against
the order's old price, in whole cents and a remainder.

Every field is then coded by the engine of stages 2 and 3: tables of
bit-history states, state maps, a mixer and an APM. The codec is new; the
engine is not. What changes is where the contexts come from: the stock,
the type of the last message, the order's side, whatever predicts the
field at hand.

Both directions keep the same state and change it at the same moment,
after each message is complete, so they cannot drift apart. The order
table is bounded, like every table in cpress: when an order's bucket is
full, the oldest order in it goes, and a later message about that one
codes its reference in full. On the day file that happened 3,768 times in 268,744,780
messages.

What each part is worth, from the prototype the codec was built from; the
shipped codec makes the last row within 1,820 bytes:

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="figures/itch-parts-dark.svg">
  <img alt="Bytes per message as parts of the ITCH model are added: every value as it is, 6.967; with differences, 4.551; with the order table, 3.905; with new prices as they are, 3.875; with smaller tables, the design, 3.884." src="figures/itch-parts-light.svg">
</picture>

| The ITCH model, whole day | Bytes/message | Change |
|---|---|---|
| Every field in its contexts, every value as it is | 6.967 | |
| Differences: timestamps, references and match numbers against the last | 4.551 | −34.7% |
| The order table: an order named by its place, its fields against the order | 3.905 | −14.2% |
| A new order's price as it is, in place of against the last add | 3.875 | −0.8% |
| **The design:** history tables a quarter the size | **3.884** | +0.2% |

Naming the stock by recency is in every row; coded as its two bytes in
context instead, it costs 3.1% more.

**Where the bytes go.** Half of every message is now its timestamp: the
gap since the last message is close to noise, and nothing here explains
it.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="figures/itch-bytes-dark.svg">
  <img alt="Bits per message by field: timestamp 16.33, 53%; stock in order messages 3.52; stock in adds 2.73; the order's place 2.41; add price 1.54; message type 1.51; add shares 0.95; add reference 0.93; add side 0.38; everything else 0.77." src="figures/itch-bytes-light.svg">
</picture>

**The result.** Over the whole of 30 December 2019, 8,251,407,909 bytes:

| Compressor | Bytes | Bytes/message |
|---|---|---|
| **cpress `itch`** | **1,043,688,733** | **3.884** |
| Columns, the best of three each (the strong baseline) | 1,632,396,116 | 6.074 |
| Columns, `zstd -19` each (the fair baseline) | 2,159,565,702 | 8.036 |
| `xz -9` | 2,488,804,620 | 9.261 |
| `zstd --ultra -22` | 2,744,447,907 | 10.212 |
| `gzip -9` | 3,475,084,776 | 12.931 |

36.1% smaller than the strong baseline, and 51.7% smaller than the fair one.
On 30 July 2019, which was not looked at while the codec was designed, `itch`
makes 3.843 bytes a message and is 51.4% smaller than the fair baseline there:
the constants chosen on one day hold on another.

**The cost.** `itch` compresses at 7.4 MB/s, faster than every baseline
at these settings: 2.2 times the fair baseline's speed, 7 times `xz -9`'s.
It decompresses at 6.5 MB/s, 7 times slower than `xz` and about 100 times
slower than `zstd`, because the decoder runs the same model as the
encoder and does the same work. cpress is an archival tool: a file is
compressed once and read rarely.

## 6. Understanding words

`mix9` sees English as bytes. Its word contexts know which word is being
spelled, but it still spells it: "because" is seven predictions of a
letter, made again every time the word appears, each a little uncertain.
The ITCH codec gained most by coding what the bytes mean rather than the
bytes, and text has an obvious unit of meaning above the byte: the word.
Codec 5, `words`, gives each frequent word of the input a short code of
its own, and lets `mix9`'s model predict the codes.

**The transform.** Before the model sees anything, the compressor reads
the input twice. The first time it counts every word: a run of 2 to 40
ASCII letters, in lower case, with a capital first letter, or all in
capitals. Every word seen at least 16 times goes into a dictionary,
commonest first. The second time it writes a new stream: the dictionary,
one word to a line, then the text with each dictionary word replaced by a
code of one, two or three bytes:

| In the text | In the stream |
|---|---|
| a dictionary word, as written in the dictionary | its code |
| the same word with a capital first letter | a flag byte, then its code |
| the same word in capitals | another flag byte, then its code |
| any other byte | itself, after an escape byte if it collides with a code or flag |

For example, if `the`, `cat` and `because` are in the dictionary and
`barked` is not, `The cat barked because THE dog` becomes: the
capital flag and the code for `the`, a space, the code for `cat`, a
space, `barked` letter by letter, a space, the code for `because`, a
space, the capitals flag and the code for `the`, and so on.

The 48 commonest words get one-byte codes, the next 3,840 two-byte codes,
and up to 73,728 more three-byte codes. The code bytes are the 96 byte
values of 128 or more that the input uses least, chosen per file; the
flags are the rarest control characters. `mix9`'s word contexts already
count every byte of 128 or more as a letter, for UTF-8, so a code is a
word to them too and the word contexts keep working. Within each code
length the words are sorted alphabetically, which makes the dictionary
compress well and gives similar words similar codes. The decompressor
reads the dictionary back from the stream and undoes the rest; the
dictionary is part of the archive, so nothing about English is built
into the program.

This is a **word-replacing transform**, a technique with a literature
[[8]](#references); on the Large Text Compression Benchmark, Alexander
Rhatushnyak's `drt` makes lpaq1 4.5% smaller on `enwik8` with a
dictionary shipped beside the program, and mcm 0.83 builds one from the
input, as this does [[2]](#references) [[9]](#references).

**What it is worth.** A throwaway prototype measured the choices before
the codec was written, with `mix9` unchanged behind it; the settings were
chosen on `enwik8` and only measured on `enwik9`:

| On `enwik8` (`mix9` alone: 19,687,838) | Bytes | Change |
|---|---|---|
| The prototype's first settings: words seen 8 times, all 128 high bytes as codes | 19,059,231 | −3.19% |
| Codec 5's: words seen 16 times, the 96 rarest high bytes | **19,048,520** | **−3.25%** |
| The first settings, but words seen 4, 32 or 64 times | 19,054,872 to 19,075,923 | about the same |
| The first settings, but no case flags | 19,209,032 | −2.43% |
| The first settings, but the dictionary in order of frequency | 19,279,033 | −2.08% |
| The first settings, but the space before a coded word dropped and its absence flagged | 19,595,338 | −0.47% |

Dropping the space before a word, which shortens the stream most, was the
worst of them: `mix9` predicts a space after a word almost perfectly, so
removing it saves little, and the flag for a word with no space before it
costs much more.

**Why it is also faster.** The transformed `enwik9` is 624 million bytes,
62% of the input. The model's time is per byte it codes, so it does 38%
less work, and in the prototype the transform itself cost 14 ns a byte one
way and 6 the other. A change that makes a context mixer's output smaller usually makes it
slower; this one does both.

**The model behind it.** With the stream that much shorter, the model can
afford more. Codec 5's model, `Mix10`, is `mix9`'s with an order-7 table
and a largest level of 25, four times the memory, 4,228 MiB: the same
class, made a template on its number of orders and its largest level, so
that codec 3's output is untouched. The other additions measured on codec
5 were not worth their time: a second mixer and a third APM together were
0.43% smaller on `enwik8` for 17% more time.

**The result,** on Windows with MSVC, every round trip checked:

| | `mix9` (codec 3) | `words` (codec 5) | Change |
|---|---|---|---|
| `enwik8` bytes | 19,687,838 | **18,846,644** | −4.27% |
| `enwik9` bytes | 165,953,692 | **151,906,618** | −8.46% |
| `enwik9` compress ns/B | 454.2 | **364.7** | −20% |
| `enwik9` decompress ns/B | 561.4 | **452.5** | −19% |
| Model memory | 980 MiB | 4,228 MiB | |

The gain grows with the file, as a dictionary's should: the more text, the
more words recur often enough to be worth a code, and the more often each
code is used.

**Doing less where the model is sure.** Codec 6, `words2`, is codec 5 with
three shortcuts, after mcm 0.83 [[9]](#references):
- **A predicted-byte flag.** While the match model has agreed for 12 bytes
  or more, one decision can come before the byte: "it is the match's
  guess". When the guess is right, that decision is the whole byte, and
  nothing else predicts or learns it. A small model of its own predicts
  the decision from the match's length, its recent outcomes, and whether
  the guess was right before in the same context. The flag is coded only
  when that model is 95% sure or more.
- **The APMs** are skipped on a bit the mixer is already more than 99.7%
  sure of.
- **The mixer** does not learn from a bit it predicted within 20 parts in
  4096.

With a model of the flag that knew only the match's length and its last
few outcomes, the flag was right 82% of the time and made the file 1.75%
larger. The full model codes those bytes for about a quarter of a bit
each, so a flag must be right nearly always to pay. With the context and
the gate, it was right 99% of the time and made the file smaller. Its two
table reads also cost as much time as the bytes it skipped, until they
were fetched a byte early and the flag was weighed only on long matches:
as in section 4, memory sets the speed, not arithmetic. The prototype's
record is in the stage 8 brief.

| | `words` (codec 5) | `words2` (codec 6) | Change |
|---|---|---|---|
| `enwik8` bytes | 18,846,644 | **18,838,765** | −0.04% |
| `enwik9` bytes | 151,906,618 | **151,497,460** | −0.27% |
| `enwik9` compress ns/B | 358.8 | **292.9** | −18% |
| `enwik9` decompress ns/B | 423.8 | **366.1** | −14% |
| Model memory | 4,228 MiB | 4,236 MiB | |

Both codecs were timed the same night; `words` has become faster since
stage 7's record without changing a byte (appendix, stage 8). The gain in
time grows with the file, as the share of bytes a long match predicts
does: a quarter of `enwik9`'s word stream, an eighth of `enwik8`'s.

## 7. How `words5` works

Sections 1 to 6 tell how cpress was built. This one describes the
codec it uses by default, `words5`, codec 9, as it is now, in the order
its code runs: once a file, once a byte, once a nibble and once a bit.
Its model is one file, `src/model/words5_model.hpp`, and the loop that
drives it is `src/codec/bitwise.hpp`. It makes `enwik8` 18,239,580 bytes
and `enwik9` 143,931,048, in at most 1,460 MiB.

Each part's worth below is what it gained when it was added, in the
codec of its day, as the appendix and the stage briefs record. Parts
overlap, so their worths do not add up.

### Once a file: the transform and the level

**The word transform** (section 6) turns the input into the stream the
model codes: the dictionary, then the text with each frequent word
replaced by a code of one to three bytes. With `mix9` behind it, it made
`enwik8` 3.25% smaller, and it shortens `enwik9` to 62% of its length,
so the model does 38% less work.

**The level** sets the model's memory from the stream's size: the
smallest level, from 10 to 22, that gives about two bytes of table for
each byte of the stream. `enwik8` gets level 19 and `enwik9` level 22.
At 22 the tables but orders 1 and 2 have 1,232 MiB, sized one by one:
64 for order 3, 112 for order 4, 216 each for orders 5 to 7, 64 for the
word, 192 for the bigram and 128 and 24 for the two class contexts.
Each level below halves every one. Orders 1 and 2 have too few contexts
to fill more: a quarter of a MiB and at most 8.

### Once a byte: the flag

While the match model has agreed with the stream for 12 bytes or more,
a byte can be coded as one decision, "the byte is the match's guess"
(`offer_flag`). A small model of its own predicts that decision, and the
flag is coded only when it is 95% sure or more. A hit is the whole byte:
it joins the context and nothing else learns it. A miss rules the guess
out, so once seven of the byte's bits agree with it the eighth is
certain, and is not coded (`forced_bit`). The flag came in `words2`:
0.27% smaller on `enwik9`, and 18% faster compressing and 14%
decompressing, since a quarter of `enwik9`'s stream lies in long
matches.

### Once a nibble: eleven tables

The model predicts from eleven contexts, each a table:
- **orders 1 to 7**: the last one to seven bytes;
- **the word** being spelled, and **the bigram**, that word with the
  word before it;
- **the long and short class contexts**: the last 12 and the last 6 bytes,
  each reduced to one of 16 classes (space, digit, lower case, a
  transform code, a full stop and so on), which see the shape of the
  text where the bytes are too many to have been seen together.

Each context and the nibble about to be coded give a key
(`table_keys`), and each table selects the key's slot for the nibble
(`select_slots`): the fifteen bit-history states of section 3, one at
each node of the nibble's tree, so a table is read twice a byte, not
eight times.

**Run tables.** Most contexts in a large file have only ever gone one
way. A `RunTable` keeps such a context as a *run*, which way and how
often, in 30 bits, where a slot takes 16 bytes. A 64-byte line holds
four ways, each a slot or a group of four runs, and a key's slot and
runs share the line, so one fetch finds either. A run is exact: unpacked into a scratch
slot, it predicts what a slot would have. When the nibble leaves the
run's path, the context gets a slot. Once a nibble, `select_runs` notes
for orders 3 to 7 which run each is on and how often it has been seen.

What they are worth:
- bit histories and checked slots, against stage 2's counters: 3.4%
  (`mix9`);
- the word contexts: 3.4%, and the word before alone 1.6% (`mix9`);
- the class contexts: 1.95% for the long one and 0.54% more for the
  short (`words3`'s prototype, on the first 30 MB of `enwik8`);
- orders 6 and 7: without them `enwik9` is 1.69% larger, 0.74% without
  order 7 alone (`words3`'s prototype);
- runs: 1.72% smaller than slots alone in the same memory, about what a
  doubling of the slots buys (`words5`'s prototype). With them `words5`
  is 0.60% larger than `words4` on `enwik9` in a quarter of the memory.

### Once a bit: thirteen predictions

`predict` turns each table's state at the current node into a
probability through the table's **state map**, and stretches it. Two
inputs join the eleven: the match model's, which bets on the bit the
last occurrence of the recent bytes had there, more strongly the longer
the match; and a **bias**, a constant, which lets the mixer shift its
answer where all the inputs are off the same way. Without the match
model, and the weight sets it helps choose, `mix9` was 3.2% larger; the
bias made `words3`'s prototype 0.18% smaller.

### Once a bit: two layers of mixing

**The first mixer** weighs the thirteen with one of 262,144 weight
sets, chosen each bit by the classes of the last two bytes, how long the
match has run and the bits of the byte so far. With that many sets, most
see few updates, so each learns fast at first: its rate starts at 13.6
times the base and decays to the base over 202 updates.

**Two more mixers** weigh the same thirteen inputs, one choosing its
weights by a hash of the last two bytes, one by the word's length, the
last byte's class and the match. Those three are the first layer. The
second is a **final mixer**, which weighs their three outputs. Its weights are chosen by the bits of the byte
and by the runs: the highest of orders 3 to 7 whose run the byte is
still on, how often that run was seen, and whether a second order's run
is on it too, 31 choices (`run_selection`). A run seen four times or
more says the byte will very likely follow it; a run seen once says much
less. The choice is made without branches, since which runs the byte is
still on changes from bit to bit.

What they are worth:
- weights chosen each bit by the last byte's class, the word's length
  and the match, against `words2`'s by the previous byte and the match:
  1.12% alone; by the classes of the last two bytes, 0.28% more
  (`words3`'s prototype, first 30 MB);
- the decaying rate: 0.20% there, 0.02% with `words2`'s 1,024 sets;
- the two more mixers and the final mixer, with order 6 and the third
  APM that came with them: 1.07% on `enwik9` (`words4`);
- the final mixer's choice by runs: 0.06% on `enwik9` (`words5`).

### Once a bit: three APMs

When the final mix is more than 99.7% sure, it is the prediction.
Otherwise three APMs (section 3) refine it, each in its own context: the
bits of the byte with the classes of the last two bytes; with the
previous byte; and with a hash of the last three bytes. The prediction
is the average of the mix and the three. Without its two APMs `mix9`
was 1.1% larger; the third made the first 30 MB of `enwik8` 0.11%
smaller in `words4`'s prototype, and keying the first by the classes
0.11% in `words3`'s.

### After each bit: learning

The coder codes the bit at the probability `predict` gave, and `update`
shows every part the bit that came. The first layer's three mixers skip
a bit the final mix predicted within 20 parts in 4,096, the final mixer
learns every bit, and the APMs learn only the bits they refined. Every table's state
and state map learn, and so does the match model. When a nibble ends,
the tables select the next one's slots; when a byte ends, `push_byte`
moves the context on a byte (`next_context`): the history, the words,
their keys, the classes and the word's length. It also chooses the
weight sets and APM contexts the next byte will use.

`update` is never inlined. Inlined into both coding loops, GCC's loops
ran about 10% slower.

### Ahead of time: hints

The tables are far larger than the processor's caches, so most lookups
wait for memory unless asked for early (section 4). `words5` asks in
three ways, and none changes a prediction:
- the compressor knows the next byte, so at each byte it fetches
  everything coding the next one will read: every table's line for both
  its nibbles, the match model's entry and, during a match, the flag's
  (`prefetch_after`);
- the decompressor, during a match, does the same for the match's guess
  (`prefetch_from_match`);
- otherwise it fetches as the bits arrive: after three bits of a nibble,
  both lines the second nibble might need; after seven bits of a byte,
  when no match runs, what both bytes it might be will need
  (`prefetch_decoded`). Fetching four candidates a bit earlier was
  slower than none.

The hints are computed from a copy of the model's state by the same key
functions the model selects with, so a hint cannot fetch the wrong line.
With large pages, stage 4's hints took 34.6% off `mix9`'s time
compressing and 18.2% decompressing; the decompressor's guess alone was
8.6%. For `words2` they are what made the flag pay.

## 8. Where cpress sits

Compressors trade size for time, and no single number ranks them. Times
here are in nanoseconds per byte of input, **ns/B**: 300 ns/B is about
3.3 MB a second. The figure puts cpress's codecs beside the compressors
people use, measured on one machine, each alone on one pinned processor,
the fastest of three runs each way, every round trip checked. A codec
that another of cpress's beats on size and both speeds, `mix9` and
`words` (both beaten by `words2`) and `words5` (by `words4`), is in the
table but not the figure. The appendix has the commands: stage 6's
[sitting](#stage-6-the-text-compressors-on-enwik8) for the others,
stage 7's for [mcm](#stage-7-mcm-083-on-this-machine), and stage 11's
for [cpress's codecs](#stage-11-codec-9-words5), timed together on 6
December 2026.
The three hollow points are among the strongest programs the Large Text
Compression Benchmark lists a size of `enwik8` for [[2]](#references), too
slow to run here: their sizes are exact, their times the benchmark's,
measured on other machines.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="figures/ratio-speed-dark.svg">
  <img alt="Compressed size of enwik8 against nanoseconds per byte, compressing and decompressing, log scale, for the programs in the table below." src="figures/ratio-speed-light.svg">
</picture>

| `enwik8` | Bytes | Compress ns/B | Decompress ns/B |
|---|---|---|---|
| cmix v21 † | 14,623,723 | 622,949 | 638,442 |
| nncp v3.2 † | 14,915,298 | 241,871 | 238,670 |
| paq8px_v206fix1 † | 15,849,084 | 291,916 | 294,847 |
| **cpress `words4`** | **17,880,631** | **624.4** | **794.3** |
| **cpress `words3`** | **18,033,918** | **397.7** | **505.1** |
| mcm 0.83, `-x11` | 18,234,412 | 377.1 | 373.4 |
| **cpress `words5`** | **18,239,580** | **737.8** | **822.6** |
| **cpress `words2`** | **18,838,765** | **342.4** | **446.9** |
| **cpress `words`** | **18,846,644** | **365.5** | **457.1** |
| **cpress `mix9`** | **19,687,838** | **410.4** | **528.6** |
| lpaq1, option 9 | 19,755,948 | 684.0 | 725.3 |
| bsc 3.4.0 | 20,803,016 | 50.4 | 36.5 |
| 7-Zip 23.01, PPMd | 21,060,855 | 199.2 | 196.7 |
| **cpress `mix6`** | **22,527,170** | **362.6** | **368.6** |
| xz 5.4.5, `-9e` and a 1 GiB dictionary | 24,703,772 | 747.8 | 8.6 |
| zstd 1.5.5, `--ultra -22` | 25,333,695 | 702.1 | 1.6 |
| brotli 1.1.0, `-q 11 -w 24` | 25,742,001 | 1,504.0 | 2.0 |
| bzip2 1.0.8, `-9` | 29,008,758 | 45.4 | 23.4 |
| gzip 1.12, `-9` | 36,445,247 | 42.1 | 4.7 |

† From the benchmark, timed on `enwik9` on its own machines.

What the figure says:

- **`words4` is the smallest program measured here, then `words3` and
  mcm 0.83.** `words4` is 1.9% smaller than mcm and takes 1.7 times as
  long compressing and 2.1 times decompressing; `words3`, 1.1% smaller,
  about as long compressing and 1.4 times decompressing. Both are context
  mixers, and both build a dictionary of words from their input
  (section 6).
- **`mix9` is faster than lpaq1,** the program its design follows, on this
  machine: it takes two fifths less time compressing and a quarter less
  decompressing. That is
  stage 4's work. Before it, at `v0.3`, `mix9` ran at 696 and 727 ns a
  byte on this machine (appendix, stage 4), almost exactly lpaq1's speed.
- **The programs most people use decompress 60 to 330 times faster.**
  gzip, zstd, xz and brotli rebuild a file by copying strings they have
  already written, which costs a few nanoseconds a byte; a context mixer
  has to predict every bit again. They pay for it in size: 25 to 36 MB.
- **bsc** is the strongest trade on the chart: 20.8 MB at 37 to 50 ns a
  byte, by sorting the file so that bytes in similar contexts sit together
  (the Burrows–Wheeler transform) and coding the result. `words2` is 9%
  smaller, at 7 to 12 times the time.
- **The top of the benchmark** is 16% to 22% smaller than `words2`, at
  500 to 1,800 times the time, on machines that are not this one. paq8px
  and cmix mix far more models than cpress, cmix with neural networks
  among them, and nncp predicts with a Transformer, the kind of network
  large language models are built on
  [[2]](#references) [[7]](#references) [[10]](#references).

**On `enwik9`,** the first 1 GB of the same dump and the file the benchmark
ranks on, `mix9` makes **165,953,692 bytes, 1.328 bits a byte**, at 454 ns
a byte compressing and 561 decompressing. lpaq1 makes 164,508,919
[[2]](#references): on a file ten times larger, the order is reversed,
by 0.9%. A model of fixed size would explain it: `mix9`'s 980 MiB of
tables hold a tenth as much per byte of `enwik9` as of `enwik8`, and lpaq1
at option 9 has 1.5 GB. The order against bsc reverses as well. With a
block of 1,000 MB, bsc 3.25 sorts all of `enwik9` at once and makes
163,884,462 bytes, 1.2% under `mix9`, at 23 ns a byte compressing and 8
decompressing on its tester's machine [[2]](#references): a block that
grows with the file, against tables that do not.

`words2` makes **151,497,460 bytes of `enwik9`, 1.212 bits a byte**, at 293
ns a byte compressing and 366 decompressing; `words` makes 151,906,618
(section 6). The benchmark ranks on the size plus a zip of the
decompressor, source or executable, whichever is smaller; cpress's source,
zipped, is 112,714 bytes, which makes **151,610,174** in all (`words`'s
total was 152,011,608 and `mix9`'s 166,051,214). Of the 238 programs in
the benchmark's table on 17 November 2026, that would place 43rd, as
`words` would, where `mix9` would place 61st.

The benchmark also marks a frontier: a time is underlined when no smaller
program is faster. No program smaller than `words2` in that table
compresses faster than it, so by the table's own rule it is on the
compression frontier. The table's times come from different machines, so
the program just above it, mcm 0.83 by Mathieu Chartier, was measured on
this one. mcm is 4.4% smaller, 144,854,575 bytes of `enwik9`, at 334 and
347 ns a byte under WSL [[9]](#references). Under WSL on 19 November,
`words2` ran at 313 and 424 (appendix, stage 8): 6% faster than mcm
compressing, and 22% slower decompressing. For decompression, mcm is the
one smaller program in the table that is also faster. mcm too builds a
dictionary from its input, and stage 8 took its shortcuts; what else
separates the two is in issue #4.

Stages 9 and 10 passed it, and the program above it. `words3`, codec 7,
makes 144,613,104 bytes, 144,734,323 in all, under mcm's 144,934,149.
`words4`, codec 8, makes **143,070,644 bytes, 1.145 bits a byte**, at 545
ns a byte compressing and 621 decompressing, and **143,193,451** in all:
under drt|lpaq9m's 144,054,338, which would place it 38th. Every program
smaller than `words4` in the table is at least 2.3 times slower each way,
so it would be on both time frontiers. It would be on no memory
frontier: smaller programs run in 1.6 GB, and `words4`, which streams,
peaks at 5,840 MB decompressing `enwik9`, under mcm's 5,961 (appendix,
stage 10; stage 10's brief).

**The memory frontier.** The benchmark also underlines a program's
memory when no smaller program needs less. drt|lpaq9m keeps that
underline at 1,542 MB, and stage 11 took it with codec 9, `words5`:
`words4`'s model in a quarter of the memory. Its tables were full, but
not of what they seemed. At the end of `enwik9`, three slots in five
in the fullest tables held a context that had only ever gone one way,
and such a context is fully described by which way and how often: its
bit-history states follow from those two (section 3). So `words5` keeps such a context as a **run**, 30 bits in
a group of four that shares a cache line with the slots, and gives it
slots only when it branches. A run predicts exactly what its slots
would have, and on `enwik8`, at equal memory, runs were worth about a
doubling of the tables. The final mixer also chooses its weights by
which order's run the byte is still on. `words5` makes `enwik9`
**143,931,048 bytes, 1.151 bits a byte**, at 650 ns a byte compressing
and 728 decompressing (813 and 867 at `v1.5`, the same archive), and
peaks at 1,460 MiB (1,531 MB)
decompressing it. With its decompressor's source zipped, for text only,
the total is **144,032,220**, 22,118 bytes under drt|lpaq9m's: by the
table's rules, the time and memory of `words5` would all be underlined
(appendix, stage 11). At `v1.6`, whose zip is smaller, it is
**144,019,861**.

**Since then.** The figures above are for the table of 17 November 2026.
On 29 November it gained `enwik9-mcm-reading-order` 0.1.0, which predicts
revision fields, repeated titles and link labels of `enwik9` before running
mcm 0.83: 143,624,805 bytes in all, at 630 and 628 ns a byte on its
authors' Xeon Gold 6548N. In the table of 18 December it is smaller than
`words5` and faster both ways, so `words5` keeps only the memory underline
(the new entry lists no memory). `words4` is still smaller, by 431,354
bytes, and no smaller program lists a faster time. The times are from
different machines: mcm 0.83 alone takes 334 and 347 ns a byte on the one
used here, so there the new entry may well be faster than `words4`; it has
not been run here.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="figures/size-memory-dark.svg">
  <img alt="The total of enwik9 with the zipped decompressor against peak memory, log scale, for every program in the Large Text Compression Benchmark from 120 to 160 MB. words5, 144.03 MB in 1,531 MB, is on the memory frontier, just below and left of drt|lpaq9m at 144.05 MB in 1,542 MB; a close-up separates the two." src="figures/size-memory-light.svg">
</picture>

Measured here, lpaq1 and xz make the benchmark's sizes to the byte, and
bzip2 the size of its row for version 1.0.3. gzip's differs by one byte,
which the file name gzip keeps in its header would explain: here it was
`input`. The other programs are newer versions than the benchmark lists.

### Why not a language model

Section 1 says a language model in front of an arithmetic coder is a
compressor. The top of the benchmark already is one of a kind: nncp, by
Fabrice Bellard, makes `enwik9` 106,632,363 bytes with a Transformer, and
107,261,318 with its decompressor counted [[10]](#references), 29% under
`words2`'s total. Four things keep a general-purpose compressor from
simply being a large language model trained in advance:

- **The decompressor needs the model.** Decoding needs the same
  probabilities, so a model trained in advance has to travel with the
  decompressor, and its size is part of the cost; the benchmark counts
  the decompressor for that reason [[2]](#references). Delétang and
  others measured it on `enwik9` in 2048-byte pieces: a model of 70
  billion parameters, Chinchilla, wrote them in 8.3% of their size, but
  with its parameters counted the result was 14,008% of the input, where
  gzip's was 32.3% [[11]](#references). nncp's whole program, zipped, is
  628,955 bytes [[10]](#references), so what it knows about English it
  learns from the file, as cpress does.
- **Every machine must compute the same probabilities.** One probability
  that differs in its last bit between the machine that compressed and
  the one that decompresses, and everything after it decodes wrong.
  Floating-point arithmetic need not agree to the last bit across
  processors, libraries and graphics cards; cpress uses none (section 9).
- **Time.** nncp takes about 242,000 ns a byte on the benchmark's machine
  [[2]](#references): close to three days for `enwik9`, where `words2`
  takes about five minutes.
- **Data no language model has read.** A model of English knows nothing
  of an order book. Section 5's gain came from modelling one.

A model trained in advance does win where both sides already have it and
the input is short: cpress starts every file knowing nothing, and in a
short message has no time to learn.

## 9. Why it can be trusted

A compressor that loses data is worse than none. cpress is built so that
the ways it could go wrong are ruled out by construction, and what cannot
be ruled out is tested.

- **One predictor, both ways.** The compressor and the decompressor call
  the same model code. In the ITCH codec, each field is coded by one
  function written once for both directions, so the two cannot disagree
  about which field comes next or what it is expected to be.
- **Integers only.** No floating point in any model or the coder, so an
  archive decodes the same on every compiler and processor. The `mix9`
  archive of `enwik8` has the same CRC-32 checksum, `6ee44655`, built
  with MSVC and with GCC.
- **Every archive is untrusted.** Every size and count read from an
  archive is checked before it is used; memory is allocated in proportion
  to the bytes present, never to a size the archive claims; a model's
  tables come from a level checked against a compile-time maximum. The
  mixer clamps its weights not because compression needs it (no weight on
  `enwik8` passes 1.6) but because a crafted archive could otherwise walk
  a weight into overflow. A malformed archive is an error and nothing
  else: not a crash, a hang or a runaway allocation. Corruption and
  mutation tests check it for every codec, and in CI libFuzzer, a tool
  that feeds the decoder endless altered archives looking for one that
  breaks it, runs on every push and every night.
- **Formats are permanent.** Once a codec ships, its id and its output are
  fixed. A small archive for each is checked in as bytes, and the tests
  check that it decodes, and that its input still compresses to exactly
  those bytes.
- **Every push is built and tested** with MSVC, GCC and Clang, on Linux,
  macOS and Windows, and under the address and undefined-behaviour
  sanitizers, which stop the program at the first out-of-bounds access or
  undefined operation.

## 10. What is left

The classical design is finished. What the stages measured and left:

- **For text,** stage 8 left `words2` 4.4% behind mcm 0.83 on `enwik9`, a
  program of the same class at about the same speed, and the stages since
  closed that gap. Stage 9 took mcm's byte classes and
  per-bit mixer weights: codec 7, `words3`, makes `enwik9` in 144,613,104
  bytes, 144,734,323 with its source zipped, under mcm's 144,934,149, and
  decodes 12% more slowly than `words2` (appendix, stage 9). Stage 10
  added order 6 back and a second layer of mixers: codec 8, `words4`,
  makes it in 143,070,644, 143,193,451 with its source, under drt|lpaq9m's
  144,054,338, at 545 and 621 ns a byte (appendix, stage 10). Stage 11
  put that model in a quarter of the memory with runs: codec 9,
  `words5`, makes it in 143,931,048 in 1,460 MiB, 144,019,861 with its
  source at `v1.6` (appendix, stages 11 and 12). No codec gives the
  mixers a second input for each context; a prototype that did made
  `enwik8` 0.28% smaller for about a fifth more time (#61). Closing the
  gap to the top of the benchmark takes what cmix does: neural networks
  over hundreds of models, at several hundred times the running time
  [[7]](#references).
- **For market data,** a new order's price against the best price levels
  of its stock (−0.5%), and executions named by their place in a queue at
  each price (at most about half a percent). The timestamps, half the
  archive, were measured after `v1.5` and are close to noise: every
  context tried, the order's age among them, was worth 0.6% of their
  bits, a third of a percent of the archive (appendix, stage 5).
- **For other kinds of data,** nothing in cpress was designed, and the
  Silesia corpus, twelve files of text, programs, databases and images,
  shows how far the text codecs carry: `words4` is the smallest cpress
  codec on all twelve, 40,681,546 bytes in all, 15% under 7-Zip's PPMd
  and 16% under `xz -9e`. Two files are lost to them, a star catalogue of
  fixed-size binary records by 1.0% to `xz` and an x86 program by 4.2% to
  PPMd: a model of records and a transform of jump addresses are what
  cpress lacks there (appendix, the Silesia corpus).
- **For speed,** the arithmetic itself, which stage 7 profiled: the
  history tables, the state maps and the two APMs take most of it, and
  fetching the second APM's next curve early makes compressing 3 to 6%
  faster without changing a byte (#15). After `v1.5` codec 9 became 8 to
  9% faster with the same archives (appendix, stage 11), and its run
  tables another 2 to 4% (#39); what is left of their cost needs a new
  codec to change. Vectorised by the compilers, the mixers ran fewer
  instructions but took longer (#38, section 4); two reads of the kind
  that made them slower, found in the code as it stood, were fixed
  instead, 4 to 6% for codec 8 under MSVC.
  The decoder still waits for memory. Given the true bytes to fetch ahead
  with, as the encoder has,
  `words2` decompressed the 30 MB slice 17% faster, and the second
  nibble's buckets alone were about half of that: issue #19 is a table
  laid out so that both nibbles are found from one address. Then threads:
  a codec that splits its input into blocks and codes them at once, each
  with a model of its own, trading compression for speed. For ITCH that trade is poor: an
  order message refers to an order added minutes or hours earlier, which
  a block that starts fresh does not have.

## Words used in this document

| Word | Meaning | Section |
|---|---|---|
| APM | Adaptive probability map: a learned correction of the mixer's probability, per context | [3](#3-remembering-more-than-a-count) |
| Arithmetic coder | Writes each bit in about −log₂ *p* bits by narrowing a range of numbers | [1](#1-compression-is-prediction) |
| Bit-history state | One byte summarising how many 0s and 1s a context has seen, recent ones weighted more | [3](#3-remembering-more-than-a-count) |
| Bits a byte | Archive bits per input byte; the input has 8 | [1](#1-compression-is-prediction) |
| Bucket, slot, check | A 64-byte group of four slots; a slot holds one context's statistics, and a check tells which context owns it | [2](#2-many-guesses-one-answer), [3](#3-remembering-more-than-a-count) |
| Cache, cache line | The processor's small fast memories, and the 64 bytes they fetch at once | [4](#4-waiting-for-memory) |
| Codec | One shipped design, named in the archive: `order0`, `mix6`, `mix9`, `itch`, `words` to `words5` | [How to read this](#how-cpress-works) |
| Context, order *n* | What a model looks at to predict; order *n* means the last *n* bytes | [2](#2-many-guesses-one-answer) |
| Context mixing | Many models' predictions combined by a learned mixer: the kind of compressor cpress is | [2](#2-many-guesses-one-answer) |
| `enwik8`, `enwik9` | The first 100 MB and 1 GB of an English Wikipedia dump, the benchmark's files | [8](#8-where-cpress-sits) |
| Fair baseline | ITCH fields split into columns, each compressed with `zstd -19` | [5](#5-understanding-the-data) |
| Strong baseline | The same columns, each by the best of `zstd -19`, `xz -9` and `mix9`, without the stock names the locate implies | [5](#5-understanding-the-data) |
| Hash | A number computed from a context, used to pick its slot | [2](#2-many-guesses-one-answer) |
| ITCH | NASDAQ's feed of every order event on its book | [5](#5-understanding-the-data) |
| Match model | Predicts the byte that followed the last occurrence of the latest bytes | [3](#3-remembering-more-than-a-count) |
| Mixer, weight set | Adds the models' stretched predictions with learned weights; one set of weights per context | [2](#2-many-guesses-one-answer) |
| Nibble | Half a byte, four bits | [2](#2-many-guesses-one-answer) |
| ns/B | Nanoseconds per byte of input; 300 ns/B is about 3.3 MB a second | [8](#8-where-cpress-sits) |
| Prefetch | Asking for memory before it is needed, so the wait overlaps other work | [4](#4-waiting-for-memory) |
| Run | A context that has only gone one way, kept as which way and how often instead of in slots | [7](#7-how-words5-works) |
| State map | Learns the probability of a 1 after each bit-history state | [3](#3-remembering-more-than-a-count) |
| Store forwarding | A read handed a number straight from a write that has not reached the cache yet; it fails, and waits, when one read needs several writes | [4](#4-waiting-for-memory) |
| Stretch, squash | ln(*p* / (1 − *p*)), probability to evidence, and its inverse | [2](#2-many-guesses-one-answer) |
| Vector instruction | One instruction that works on several numbers at once, such as eight multiplications | [4](#4-waiting-for-memory) |
| Word transform | Replacing frequent words by short codes before the model sees the text | [6](#6-understanding-words) |

## Appendix: the measurements

Until stage 6 these records were the README's results section; they are
moved here unchanged, so that every number above can be traced to the
commit, machine and sitting that made it. Sizes are facts of the code and
the input; speeds are of the sitting named.

### Stages 1 to 3: `enwik8`

`cpress-bench corpus/enwik8` (100,000,000 bytes), Windows 11, MSVC Release,
single thread. Speed is recorded, not tuned; timings vary by about 10% from
run to run on this machine.

| Codec | Commit | Size (bytes) | Bits/byte | Compress ns/B | Decompress ns/B | Peak MiB |
|---|---|---|---|---|---|---|
| `mix9` | `v0.3` | 19,687,838 | 1.575 | 778.9 | 825.7 | 1194.2 |
| `mix9`, `kMaxLevel` 22 | experiment, not committed | 19,849,694 | 1.588 | – | – | – |
| `mix9`, no match model | experiment, not committed | 20,323,230 | 1.626 | – | – | – |
| `mix6` | `v0.2` | 22,527,170 | 1.802 | 381.5 | 402.5 | 856.8 |
| `mix6`, levels capped at 20 | experiment, not committed | 23,459,891 | 1.877 | – | – | – |
| `mix6`, one weight set | experiment, not committed | 22,864,484 | 1.829 | – | – | – |
| `order0` | `v0.1` | 61,263,585 | 4.901 | 31.0 | 45.5 | 254.4 |
| `order0`, adaptation shift 4 | experiment, not committed | 61,947,984 | 4.956 | – | – | – |

The shipped rows were measured at `9362c80`, `0eb8c7d` and `1aea9b1`, on
the `stage-3`, `stage-2` and `stage-1` branches, before each stage was
merged. Their model and coder code is identical to the tagged code, which
makes the same archives.

The `mix9` archive of `enwik8` has CRC-32 `6ee44655`, on MSVC and GCC
alike. Codec 3 is frozen, so every later commit must make exactly this
archive; `cpress-bench` prints the CRC-32 of each archive it makes. Every
stage 4 row below made it.

### Stage 4: the same archive, faster

`cpress-bench --cpu 2 --repeat 3 corpus/enwik8`: pinned to one logical
processor, the fastest of three runs, the builds alternated and each run
twice; the faster of the two is shown. i9-12900K. Linux: Ubuntu 24.04 under
WSL 2, GCC 13.3, transparent huge pages on `madvise`. Windows: Windows 11,
MSVC 19.51, with the "Lock pages in memory" privilege. Both put 980 MiB of
the model on large pages. `3aa6395` has v0.3's model and coder with stage
4's benchmark; `9d35533` is stage 4. Both are commits of pull request #6,
measured before the stage was merged. Its branch is gone, but GitHub keeps
the pull request's commits: `git fetch origin pull/6/head` gets them, and
the commits cited below. `v0.4` is the pull request's last commit, file
for file.

| Build | Commit | Compress ns/B | Decompress ns/B | Change |
|---|---|---|---|---|
| Linux, v0.3 model | `3aa6395` | 695.8 | 727.0 | |
| Linux, stage 4 | `9d35533` | 472.6 | 599.1 | −32.1% / −17.6% |
| Windows, v0.3 model | `3aa6395` | 756.8 | 750.4 | |
| Windows, stage 4 | `9d35533` | 457.9 | 579.9 | −39.5% / −22.7% |

Linux from 15:08 to 15:34 UTC, Windows from 15:47 to 16:14, 12 November
2026. The stage's targets were 25% faster compressing and 10% faster
decompressing on Linux: **both are met.** `6eda504`, the commit after,
changes no model code that runs in a release build.

The first rows of this stage, at `c4d94df`, measured −26% / −7% on Linux.
Two things were wrong with them. GCC 13 inlined `Mix9::update()` into both
coding loops once they also called the hints, and the larger loops were
about 10% slower each way; `9d35533` keeps it out of line (stage 4 brief,
section 3). And the Windows rows were labelled "without large pages":
the account holds the privilege, `table_memory.cpp` enables it, and they
had them. The benchmark now reports how much of the model was on large
pages, so a row cannot be mislabelled that way again.

**Each technique alone,** `6eda504` with one line changed, not committed;
Linux, one sitting, 16:25 to 16:51 UTC, `--repeat 2`; the v0.3 row is the
faster of one run before the others and one after:

| Build | Compress ns/B | Decompress ns/B | Change |
|---|---|---|---|
| v0.3 model, `3aa6395` | 702.3 | 739.3 | |
| Large pages alone (no hints) | 623.6 | 667.7 | −11.2% / −9.7% |
| Hints alone (large pages refused) | 573.1 | 729.1 | −18.4% / −1.4% |
| Large pages and look-ahead, no guess | 463.8 | 661.5 | −34.0% / −10.5% |
| Stage 4, `6eda504` | 459.2 | 604.4 | −34.6% / −18.2% |

The encoder's look-ahead is the larger part of compression's gain. The
decoder's guess is worth 8.6% once the tables are on large pages, and
almost nothing without them: a prefetch whose address misses the
processor's page cache still waits for the page walk, and under WSL 2 that
walk crosses two page tables. That is an explanation, not a measurement.

**Where the time goes.** Levels 12 and 16 fit every history table in the
caches; they compress worse and make other archives, so they are a
measurement, never a configuration (stage 4 brief, section 4). Built with
`kMaxLevel` lowered; Linux, the sitting of the first table, level 23 at
`--repeat 3` and the others at `--repeat 2`:

| Level | Build | Size (bytes) | Compress ns/B | Decompress ns/B |
|---|---|---|---|---|
| 23 | v0.3 model | 19,687,838 | 695.8 | 727.0 |
| 23 | stage 4 | 19,687,838 | 472.6 | 599.1 |
| 16 | v0.3 model | 22,996,218 | 502.6 | 545.3 |
| 16 | stage 4 | 22,996,218 | 467.7 | 534.2 |
| 12 | v0.3 model | 30,228,770 | 464.6 | 507.0 |
| 12 | stage 4 | 30,228,770 | 453.4 | 487.4 |

At v0.3, compressing at level 23 took 231 ns/byte more than at level 12:
about a third of the time was waiting for memory. After stage 4 the gap is
19 ns, 4%; compression is bound by computation, as the brief expected.
Decompression's gap shrinks from 220 ns to 112: the decoder knows the next
byte only when the match model guesses it rightly, so a fifth of its time
is still waiting. Stage 4 is no slower than v0.3 where there is nothing to
wait for, so the hints cost less than they save even then.

`mix9` is the stage 3 codec; its target was 20 MB or better. The prototype
in its brief measured 19,687,808 bytes of ideal code length; the archive
is 30 bytes more, 25 of them the header, level byte and coder flush. It
runs at level 23 on this file, so 980.4 MiB of its peak memory is the
model. It takes about twice as long per byte as `mix6`, as the brief
expected.

The two `mix9` experiments are the ones the stage brief asked for, each
built once from `63af883` with one thing changed. `9362c80` then capped
order 2's table, which changes no prediction, so both results stand.

- `kMaxLevel` lowered from 23 to 22. The model shrinks to 524.4 MiB, about
  half, and the archive grows by 0.8%.
- No match model: its input held at 0, and the mixer's weight set chosen by
  the previous byte alone. The archive grows by 3.2%.

They were built with GCC 13 on Linux (WSL 2, same machine). That build
makes the same archive from the shipped codec as MSVC does, all 19,687,838
bytes of it, at 753 / 753 ns per byte; the experiments ran at 715 / 748
and 776 / 797.

`mix6` is the stage 2 codec, as shipped; its target was under 25 MB. It runs
at level 22 on this file, so 640.5 MiB of its peak memory is the model's
tables. The rest is the benchmark holding the input, the archive and the
restored copy at once.

The two `mix6` experiments are the alternatives the stage brief asked to be
measured. Each was built once from `0eb8c7d` with one thing changed:

- `kMaxLevel` lowered from 22 to 20. The tables shrink to 160.5 MiB, a
  quarter, and the archive grows by 4.1%.
- One weight set in the mixer, in place of 256 chosen by the previous byte.
  The archive grows by 1.5%.

They were built with GCC 13 on Linux (WSL 2, same machine), so their timings
are not in the table. That build makes the same archive from the shipped
codec as MSVC does, all 22,527,170 bytes of it, at 432 / 437 ns per byte;
the experiments ran at 379 / 392 and 427 / 443.

The `order0` rows are stage 1's: the codec as shipped, with an adaptation
shift of 5, and the alternative its brief asked to be measured. That one was
built once from `403ed8e` with the shift changed, and its timings matched
shift 5 within noise. It cannot be built from the current tree: the model
rejects a shift of 4 at compile time. `order0`'s model is 512 bytes, and its
target was 64 MB or better.

### Stage 5: market data

The stage's benchmark is a whole day of the NASDAQ TotalView-ITCH 5.0 feed,
30 December 2019: 8,251,407,909 bytes, 268,744,780 messages. The second
day, 30 July 2019, was not used in design: 8,661,679,413 bytes, 282,229,684
messages ([corpus/README.md](../corpus/README.md)). Sizes, whole days:

| Compressor | Day 1 (bytes) | Bytes/message | Day 2 (bytes) | Bytes/message |
|---|---|---|---|---|
| `cpress`, codec `itch` | **1,043,688,733** | **3.884** | **1,084,634,946** | **3.843** |
| columns, the best of three each (the strong baseline) | 1,632,396,116 | 6.074 | not run | |
| columns, `mix9` each | 1,767,206,157 | 6.576 | not run | |
| columns, `xz -9` each | 1,912,552,512 | 7.117 | not run | |
| columns, `zstd -19` each (the fair baseline) | 2,159,565,702 | 8.036 | 2,229,769,945 | 7.901 |
| `xz -9` | 2,488,804,620 | 9.261 | 2,583,326,744 | 9.153 |
| `zstd --ultra -22` | 2,744,447,907 | 10.212 | 2,852,825,202 | 10.108 |
| `zstd -19` | 2,762,730,356 | 10.280 | 2,870,437,212 | 10.171 |
| `gzip -9` | 3,475,084,776 | 12.931 | 3,615,113,099 | 12.809 |

On day 1 `itch` is **51.7% smaller than the fair baseline**, against the
45% the stage asked for, at 3.884 bytes a message against at most 4.00. On
day 2 it is 51.4% smaller, at 3.843 bytes a message: the constants chosen
on day 1 (four reference counters, prices in whole cents) hold on a day
they were not chosen on. Every baseline also does a little better on day
2, so the margin barely moves. The fair baseline is what a careful engineer gets
without a model: every field of every message type split into a column,
each column compressed with `zstd -19` in its best of three encodings (as
it is, its differences, or its differences as varints), and nothing
charged for choosing. It is a size and a compression speed, its time being
`zstd`'s alone; nothing puts the columns back together.

The strong baseline takes the smallest of `zstd -19`, `xz -9` and `mix9` on
each column, and leaves out the stock name of every message but `R` and `K`:
over the whole day the locate implies all the others. `itch` is **36.1%
smaller**, and on the slice below 35.3%. It was run with cpress 1.6.0 (issue
#62) and other work on the machine, so it is a size and not a speed.

`mix9` reads its whole input into memory and is measured on the slice below
only.

The `itch` rows are `cpress-bench --codec itch --cpu 2` at `58b5b78`;
later commits change no model code. Windows 11, MSVC 19.51, i9-12900K, one
thread, file to file, the round trip checked by size and CRC-32:

| | Day 1 | Day 2 |
|---|---|---|
| Archive CRC-32 | `db4b8546` | `c0bf8153` |
| Orders evicted from the table (2^23 entries) | 3,768 | 4,442 |
| Peak memory, compressing / decompressing | 372.8 / 1,367.1 MiB | 372.8 / 1,406.1 MiB |

Decompression's peak holds the archive; 360 MiB of each figure is the
model, on large pages. The prototype in the stage brief made 1,043,686,913
bytes of day 1 with an unbounded order table: the shipped codec is 1,820
bytes larger. The baseline rows are `bench/baselines.sh --jobs 12` on the
same machine under WSL 2, Ubuntu 24.04: gzip 1.12, zstd 1.5.5, xz 5.4.5,
one core each, 2 hours 31 minutes a day.

**Speed,** on the first 30,000,000 messages of day 1, 951,200,923 bytes,
cut with `cpress-columns --head`, each program alone on a quiet machine:

| Compressor | Size (bytes) | Bytes/message | Compress MB/s | Decompress MB/s |
|---|---|---|---|---|
| `cpress`, codec `itch` | **118,013,377** | **3.934** | **7.39** | **6.48** |
| columns, the best of three each (the strong baseline) | 182,472,548 | 6.082 | – | – |
| columns, `mix9` each | 197,596,254 | 6.587 | – | – |
| columns, `xz -9` each | 212,744,908 | 7.091 | – | – |
| columns, `zstd -19` each (the fair baseline) | 241,223,312 | 8.041 | 3.36 | – |
| `cpress`, codec `mix9` | 243,566,729 | 8.119 | 1.42 | 0.98 |
| `xz -9` | 275,980,244 | 9.199 | 1.01 | 43.51 |
| `zstd --ultra -22` | 304,533,474 | 10.151 | 0.92 | 576.84 |
| `zstd -19` | 306,219,590 | 10.207 | 1.80 | 655.55 |
| `gzip -9` | 385,060,713 | 12.835 | 1.92 | 115.89 |

The `itch` row is `cpress-bench --codec itch --cpu 2` after pull request
#23, the fastest of three runs interleaved with three of `v1.2`; the
archive has CRC-32 `269d0221`, and the order table evicted 160 orders.
The other rows are `bench/baselines.sh` with one job at a time, on
the same machine and tools; the `mix9` row is GCC 13.3. A baseline's speed
does not change with cpress's code, so they were measured once, with
`16224b8`, and stand.

`itch` compresses faster than every baseline at these settings, 2.2 times
the fair baseline's speed and 7 times `xz -9`'s. It decompresses 7 times
slower than `xz` and about 100 times slower than `zstd`: the decoder runs
the same model as the encoder, message by message, so it does the same
work. That is the trade of [docs/idea.md](idea.md), an archival tool.
At `5d2958d`, on the whole of day 2, on a quiet machine, it ran at
5.80 MB/s compressing and 5.09 decompressing, against 5.71 and 5.54 on
the slice then, so the slice's speed holds over a day.

**Prefetching** (pull request #23, the same archive byte for byte). Codec
4 was written before mix9 learned to fetch early (#15, #17). A sampling
profile of `v1.2` compressing the first 3,000,000 messages put a third
of the time in the history tables' searches, each one waiting on a
bucket of a 16 MiB table, and a sixth in the APM's refine, waiting on a
curve of a 6.9 MiB table. The field coder now asks for each as soon as it
is known: a nibble's six buckets together, a byte's second nibble (known
to the encoder at once, two candidates to the decoder after three bits),
the encoder's next byte of a number, and the APM curves the next bit can
use. On the slice above, interleaved with `v1.2` the same night, which ran
at 6.44 and 6.02 MB/s:

| Build | Compress MB/s | Decompress MB/s |
|---|---|---|
| `v1.2` | 6.44 | 6.02 |
| Prefetching | 7.39 (+15%) | 6.48 (+8%) |

The encoder gains more because it knows every value before it codes it;
the decoder learns each bit only as it decodes it. `v1.2`'s own rate is
above the 5.71 and 5.54 measured at `5d2958d`, although nothing codec 4
runs changed between them but comments, so that difference is not in the
code, and only the same-night comparison is credited here. Two more were tried and did
not pay: a decoder that fetches the first byte of a number from the two
lengths still possible after three bits, and one that fetches the first
buckets of the order's place, the tracking number, the timestamp and an
add's reference and side as soon as the stock is known. Issue #22 has
the profile and every variant.

This row replaces one of the first sitting, at `16224b8`: one run, not
the fastest of three, at 2.06 and 2.84 MB/s, with the same archive byte
for byte. The code since then does not explain the difference: pull
request #8 saves the encoder a walk, and decompression moved as much. The
day 2 run agrees with the new row, so the old one is taken as a measuring
error and not looked into further.

**What each part is worth,** from the prototype in the stage brief, whole
of day 1. Each row adds one thing to the row above; the shipped codec
makes the last row's size within 1,820 bytes.

| Design | Bytes/message | Change |
|---|---|---|
| Every field in its contexts, every value as it is | 6.967 | |
| Differences: timestamps, references and match numbers against the last | 4.551 | −34.7% |
| The order table: an order named by its place, its fields against the order | 3.905 | −14.2% |
| A new order's price as it is, in place of against the last add | 3.875 | −0.8% |
| History tables of 2^20 slots in place of 2^22 (the design) | 3.884 | +0.2% |

The stock is named in every row by how recently it was last seen; coded as
its two bytes in the context of the last two, it cost 3.1% more on a
variant of the design measured beside it.

`enwik8` through `itch`, which is not market data and goes through the
escape a byte at a time, makes 24,703,610 bytes, 1.976 bits a byte, and
round-trips.

**The timestamps, after `v1.5`.** Stage 5 left open whether the
timestamps, half the archive, could be predicted from which messages
belong to one event. A throwaway probe, outside the repository, read the
whole of day 1 and coded each gap with one estimator under several sets of
contexts: a context mixer of the gap's bit width and its top 8 bits below
the leading one, the bits below those counted as sent raw. With codec 4's
four contexts it makes 16.20 bits a timestamp, where codec 4 makes 16.33:

| Part of a timestamp | Bits |
|---|---|
| The gap's bit width | 2.95 |
| Its top 8 bits below the leading one | 7.59 |
| The bits below those | 5.66 |

The low byte of a gap of 16 bits or more carries 8.0000 bits of entropy
in 8. Of the timestamps, 50.00% are even and 10.00%, 1.00% and 0.10% are
multiples of 10, 100 and 1,000: no rounding. 1.24% of gaps are zero, so
the messages of one event rarely share a time, and 97.3% of tracking
numbers are 0.

Added to codec 4's contexts, each in turn and then all at once:

| Contexts | Bits | Change |
|---|---|---|
| Codec 4's | 16.200 | |
| The stock's own last gap, and the time since its last message | 16.161 | −0.24% |
| All known before the timestamp: the stock's clock, its last two types, the tracking number and its clock, runs of zero gaps, three types, the stock itself, and the gap predicted by the stock's, the tracking number's and the stream's last interval | 16.115 | −0.53% |
| And the order's: its age, its last message, and the gap predicted by its stock's last order lifetime, which would need the order coded before the timestamp | 16.100 | −0.62% |

At best a third of a percent of the archive, less than the price levels
that stage 5 left out at half a percent. The gaps are close to those of
many independent senders: their rate is predictable, and codec 4's
contexts follow it; the nanosecond each message arrives at is not. Not
worth a codec id.

### Stage 6: the text compressors on `enwik8`

One sitting, 17 November 2026, 22:32 to 23:07 UTC. Intel i9-12900K,
Ubuntu 24.04 under WSL 2. Every program alone on logical processor 2, the
fastest of three runs each way, every round trip compared with the input
byte for byte. The input and every output on the virtual machine's own
disk.

The `cpress` rows are `cpress-bench --codec NAME --cpu 2 --repeat 3` at
`d396ace`, built with GCC 13.3: the code of `v0.5` with codec 4's golden
archive added. Their sizes are those of the tables above, to the byte, and
the `mix9` archive again has CRC-32 `6ee44655`. Peak memory is the whole
benchmark process, which holds the input, the archive and the restored
copy beside the model.

| Codec | Size (bytes) | Bits/byte | Compress ns/B | Decompress ns/B | Peak MiB | Large pages MiB |
|---|---|---|---|---|---|---|
| `mix9` | 19,687,838 | 1.575 | 454.9 | 575.7 | 1,195.2 | 978.0 |
| `mix6` | 22,527,170 | 1.802 | 356.3 | 392.6 | 856.3 | 0.0 |
| `order0` | 61,263,585 | 4.901 | 27.5 | 32.3 | 252.8 | 0.0 |

The other rows are `bench/text-baselines.sh --cpu 2 --repeat 3`, with
the options of each program's row on the benchmark. bsc 3.4.0 (Apache-2.0,
<https://github.com/IlyaGrebnov/libbsc>) and lpaq1 were built from source
with GCC 13.3, `-O2`; the rest are Ubuntu's packages. Peak memory is the
program's own, from GNU time.

| Program | Options | Size (bytes) | Compress ns/B | Decompress ns/B | Peak MiB, each way |
|---|---|---|---|---|---|
| lpaq1 | `9` | 19,755,948 | 684.0 | 725.3 | 1,380.7 / 1,380.9 |
| bsc 3.4.0 | `-b1000 -e2 -T` | 20,803,016 | 50.4 | 36.5 | 475.9 / 475.8 |
| 7-Zip 23.01 | `-m0=PPMd:mem=1630m:o=10 -mmt=1` | 21,060,855 | 199.2 | 196.7 | 810.4 / 809.7 |
| xz 5.4.5 | `-T1 --lzma2=preset=9e,dict=1GiB,lc=4,pb=0` | 24,703,772 | 747.8 | 8.6 | 1,440.0 / 97.4 |
| zstd 1.5.5 | `--ultra -22 -T1` | 25,333,695 | 702.1 | 1.6 | 772.3 / 99.6 |
| brotli 1.1.0 | `-q 11 -w 24` | 25,742,001 | 1,504.0 | 2.0 | 203.4 / 19.1 |
| bzip2 1.0.8 | `-9` | 29,008,758 | 45.4 | 23.4 | 7.6 / 4.8 |
| gzip 1.12 | `-9` | 36,445,247 | 42.1 | 4.7 | 3.2 / 3.3 |

The 7-Zip size is of a `.7z` archive, which also stores the file's name.

### Stage 6: `enwik9`

`cpress-bench --cpu 2 H:/cpress-corpus/enwik9` at `b897982`, one run,
finished at 23:29 UTC on 17 November 2026; Windows 11, MSVC 19.51, i9-12900K,
the machine otherwise quiet. `enwik9` has MD5
`e206c3450ac99950df65bf70ef61a12d`, as the benchmark lists it.

| Codec | Size (bytes) | Bits/byte | Archive CRC-32 | Compress ns/B | Decompress ns/B | Peak MiB | Large pages MiB |
|---|---|---|---|---|---|---|---|
| `mix9` | 165,953,692 | 1.328 | `b29b2b0d` | 454.2 | 561.4 | 3,053.4 | 982.0 |

Peak memory holds the input, the archive and the restored copy beside the
model; compressing alone peaked at 2,099.7 MiB.

The decompressor for the benchmark: `include/` and `src/` as at
`b897982`, and a note of the one-line build, zipped at deflate level 9:
97,522 bytes. Built from those files by the note's one line for GCC
(13.3) and its one line for MSVC (19.51, which also needs
`advapi32.lib`), it round-trips. The Windows executable zips to 89,464
bytes, but it needs the Visual C++ runtime, which Windows does not ship,
so the source is the smaller decompressor.

### Stage 7: mcm 0.83 on this machine

One sitting on 18 November 2026, WSL 2 (Linux 6.18) on the i9-12900K, GCC
13.3, every program alone on logical processor 2, every round trip
checked. `mix9` built from a clean clone at `efe7d14`; mcm from its
repository at `02b4e7d` [[9]](#references), built by its own `make.sh`
and run by `bench/text-baselines.sh --mcm PROGRAM --only mcm`. `enwik8`
the fastest of three runs each way, `enwik9` one.

| | Bytes | Compress ns/B | Decompress ns/B |
|---|---|---|---|
| `enwik8`, `mix9` | 19,687,838 | 439.7 | 565.8 |
| `enwik8`, mcm `-x11` | 18,234,412 | 377.1 | 373.4 |
| `enwik9`, `mix9` | 165,953,692 | 431.9 | 534.5 |
| `enwik9`, mcm `-x11` | 144,854,575 | 333.8 | 346.9 |

mcm's `enwik9` is the benchmark's to the byte. Its `enwik8` is 1,117
bytes over the benchmark's 18,233,295, which the sitting did not explain;
the benchmark's note says its `-x11` row was built from "optimized source
with comments removed".

### Stage 7: codec 5, `words`

`cpress-bench --codec words --cpu 2` on Windows 11, MSVC 19.51, the
i9-12900K, the machine otherwise quiet, 18 November 2026; `enwik8` the
fastest of three runs each way, `enwik9` one. Built from the tree
committed as `85aaec9`, before the commit: the program printed
`b423cbe-dirty`, the commit below it with this change in the working
tree.

| File | Size (bytes) | Bits/byte | Archive CRC-32 | Compress ns/B | Decompress ns/B | Peak MiB | Large pages MiB |
|---|---|---|---|---|---|---|---|
| `enwik8` | 18,846,644 | 1.508 | `c9cce0c7` | 357.8 | 467.3 | 4,505.5 | 4,230.0 |
| `enwik9` | 151,906,618 | 1.215 | `9bbfbd3c` | 364.7 | 452.5 | 6,887.5 | 4,230.0 |

Peak memory holds the input, the word stream, the archive and the restored
copy beside the model; compressing `enwik9` alone peaked at 6,098.7 MiB.
Codec 5's earlier records, on the way: with `mix9`'s model unchanged
behind the transform (`1b5fe3c`), 19,048,501 and 157,526,731 bytes, at
324.7 and 412.1 ns a byte on `enwik9`; with the order-7 table at level 24
(`9346972`), 18,890,270 and 153,908,455, at 366.2 and 458.3.

The decompressor for the benchmark: `include/` and `src/` at `85aaec9`,
and a note of the one-line build, which now names `src/text/*.cpp`,
zipped at deflate level 9: 104,990 bytes. Built from those files by the
note's line for GCC 13.3, it runs. In all, 152,011,608 bytes.

The settings of the transform were chosen on `enwik8` with a throwaway
prototype and `mix9` behind it; its measurements, and the experiments on
codec 5 that were not kept, are in the stage 7 brief
([docs/stages/stage-7.md](stages/stage-7.md), sections 3 and 4).

### Stage 8: codec 6, `words2`

`cpress-bench --codec words2 --cpu 2` and `--codec words` on Windows 11,
MSVC 19.51, the i9-12900K, the machine otherwise quiet, 19 November 2026,
built at `6f3e520`. `enwik8` is the fastest of three runs each way, the two
codecs alternating. `enwik9` is one run each.

| File | Codec | Size (bytes) | Bits/byte | Archive CRC-32 | Compress ns/B | Decompress ns/B | Peak MiB | Large pages MiB |
|---|---|---|---|---|---|---|---|---|
| `enwik8` | `words2` | 18,838,765 | 1.507 | `e03abb2b` | 319.5 | 406.6 | 4,513.6 | 4,238.0 |
| `enwik8` | `words` | 18,846,644 | 1.508 | `c9cce0c7` | 355.1 | 427.7 | 4,505.8 | 4,230.0 |
| `enwik9` | `words2` | 151,497,460 | 1.212 | `0545c0a8` | 292.9 | 366.1 | 6,894.9 | 4,238.0 |
| `enwik9` | `words` | 151,906,618 | 1.215 | `9bbfbd3c` | 358.8 | 423.8 | 6,887.2 | 4,230.0 |

`words` is faster than its stage 7 record because of #15 and #17, which
changed no byte of its output. The same night, under WSL 2 with GCC 13.3,
the same way (`enwik8` the fastest of three runs each way, `--repeat 3`;
`enwik9` one):

| File | Codec | Compress ns/B | Decompress ns/B |
|---|---|---|---|
| `enwik8` | `words2` | 337.2 | 457.9 |
| `enwik8` | `words` | 374.1 | 475.9 |
| `enwik9` | `words2` | 313.0 | 424.4 |

The decompressor for the benchmark is built the way stage 7's was:
`include/` and `src/` at `64c1ea4`, the commit after these timings, which
changes no byte of output (stage 8 brief, section 4), with the note of the
one-line build, zipped at deflate level 9: 112,714 bytes. Built from those
files by the note's line for GCC 13.3, it restores `enwik9` from its
`words2` archive exactly. In all, 151,610,174 bytes.

The timings on the 30 MB slice that decided the stage are in the stage 8
brief ([docs/stages/stage-8.md](stages/stage-8.md), section 4). Its
prototype's measurements, the variants not kept among them, are in
section 2.

### Stage 9: codec 7, `words3`

Sizes, which depend on the code and the input and not on the machine,
every round trip checked:

| File | `words3`, bytes | `words2`, bytes | Change |
|---|---|---|---|
| first 30 MB of `enwik8` | 5,729,199 | 5,998,210 | −4.48% |
| `enwik8` | 18,033,918 | 18,838,765 | −4.27% |
| `enwik9` | 144,613,104 | 151,497,460 | −4.54% |

They are the prototype's, byte for byte, so its measurements stand
([docs/stages/stage-9.md](stages/stage-9.md), section 2): what each part
is worth and the variants not kept.

`cpress-bench --codec words3 --cpu 2` on Windows 11, MSVC 19.51, the
i9-12900K, the machine otherwise quiet, 27 November 2026, built at
`a71d73c`. `enwik8` is the fastest of three runs each way, `enwik9` one.

| File | Codec | Size (bytes) | Bits/byte | Archive CRC-32 | Compress ns/B | Decompress ns/B | Peak MiB | Large pages MiB |
|---|---|---|---|---|---|---|---|---|
| `enwik8` | `words3` | 18,033,918 | 1.443 | `301972c0` | 374.1 | 452.5 | 5,046.6 | 4,756.0 |
| `enwik9` | `words3` | 144,613,104 | 1.157 | `112035ad` | 344.7 | 409.0 | 7,421.7 | 4,756.0 |

Against `words2`'s record (stage 8), `enwik9` compresses 18% and
decompresses 12% more slowly. The same day under WSL 2 with GCC 13.3,
`enwik8` the same way: 385.9 and 516.7 ns a byte.

Codecs 3, 5 and 6 are no slower than at `v1.2`: on the 30 MB slice, the
fastest of three runs each way, interleaved with `main` at `807c900`:

| Codec | `main`, ns/B | `a71d73c`, ns/B |
|---|---|---|
| `mix9` | 424.8 / 525.6 | 425.8 / 524.5 |
| `words` | 350.0 / 433.8 | 351.2 / 434.0 |
| `words2` | 325.9 / 416.9 | 320.8 / 411.0 |

The decompressor for the benchmark is built as stage 8's was: `include/`
and `src/` at `a71d73c` with the note of the one-line build, zipped at
deflate level 9: 121,219 bytes. Built from those files by the note's line
for GCC 13.3, it restores `enwik9` from its `words3` archive exactly. In
all, 144,734,323 bytes, 199,826 under mcm 0.83's 144,934,149.

### Stage 10: codec 8, `words4`

Codec 8 is codec 7's model with order 6 again and a second layer: two
more mixers of the same inputs, one choosing its weights by a hash of the
last two bytes and one by the word's length, the last byte's class and
the match's length; a final mixer of the three; and a third APM, keyed by
a hash of the last three bytes ([docs/stages/stage-10.md](stages/stage-10.md)).
The prototype's rounds, the variants not kept among them, are in its
section 1.

Sizes, every round trip checked:

| File | `words4`, bytes | `words3`, bytes | Change |
|---|---|---|---|
| first 30 MB of `enwik8` | 5,686,639 | 5,729,199 | −0.74% |
| `enwik8` | 17,880,631 | 18,033,918 | −0.85% |
| `enwik9` | 143,070,644 | 144,613,104 | −1.07% |

`cpress-bench --codec words4 --cpu 2` on Windows 11, MSVC 19.51, the
i9-12900K, the machine otherwise quiet, 28 November 2026, built at
`46feb50`; later commits change no model code. `enwik8` is the fastest of
three runs each way, `enwik9` one.

| File | Codec | Size (bytes) | Bits/byte | Archive CRC-32 | Compress ns/B | Decompress ns/B | Peak MiB | Large pages MiB |
|---|---|---|---|---|---|---|---|---|
| `enwik8` | `words4` | 17,880,631 | 1.430 | `e92ee2d1` | 595.1 | 698.8 | 5,694.4 | 5,334.0 |
| `enwik9` | `words4` | 143,070,644 | 1.145 | `6b976692` | 544.9 | 620.8 | 8,069.3 | 5,334.0 |

Against `words3`'s record, `enwik9` compresses 58% and decompresses 52%
more slowly; against drt|lpaq9m's listed times, 868 and 898, it is 37% and
31% faster. The prototype, which did not prefetch the new mixers' weights
or the third APM's curve, took 658.7 and 757.3 on the same file.
The same day under WSL 2 with GCC 13.3, `enwik8` the same way: 644.2
and 826.2 ns a byte.

Codecs 3, 5, 6 and 7 are no slower than at `v1.3`: on the 30 MB slice,
the fastest of three runs each way, interleaved with `v1.3`'s build:

| Codec | `v1.3`, ns/B | `46feb50`, ns/B |
|---|---|---|
| `mix9` | 422.0 / 518.0 | 422.9 / 520.7 |
| `words` | 347.0 / 430.7 | 345.4 / 429.1 |
| `words2` | 321.9 / 411.9 | 321.2 / 412.5 |
| `words3` | 383.7 / 462.3 | 380.2 / 462.9 |

**Streamed.** Since the streaming driver (stage 10's brief, section 3),
the word codecs read and write a block at a time and `cpress-bench`
runs them file to file, so their compressing times include reading the
input three times and writing the archive. Every archive is the one
above. `enwik9`, one run, the same machine quiet, 28 November:

| File | Codec | Size (bytes) | Archive CRC-32 | Compress ns/B | Decompress ns/B | Peak MiB, compressing | Peak MiB, decompressing |
|---|---|---|---|---|---|---|---|
| `enwik9` | `words4` | 143,070,644 | `6b976692` | 568.3 | 633.1 | 5,451.7 | 5,569.1 |

Decompressing holds the model, 5,416.5 MiB, and the archive. On the
30 MB slice, interleaved with `v1.4`'s build, the fastest of two runs
each way (of three for codecs 5 to 7):

| Codec | `v1.4`, ns/B | Streamed, ns/B |
|---|---|---|
| `mix9` | 427.4 / 529.5 | 421.9 / 539.7 |
| `words` | 357.4 / 446.2 | 369.0 / 455.4 |
| `words2` | 334.0 / 428.7 | 342.2 / 424.5 |
| `words3` | 390.4 / 471.0 | 401.1 / 473.9 |
| `words4` | 628.7 / 733.6 | 640.1 / 740.9 |

Decompressing is as fast as before. Compressing a word codec takes
about 10 ns a byte more, the second pass of the transform and the
reads; `mix9` does not stream and runs as before.

**The archive streamed.** Decompression now reads the archive a block at
a time as well. The coder decodes from a window that is topped up
between bytes (between messages for `itch`), never inside one, and that
always holds at least the most the next byte or message can read. Every archive is
the one above. On 30 November, on the same machine, quiet, decompressing
`enwik9` from its `words4` archive with `cpress d` peaks at 5,429.3 MiB
of private bytes, down from 5,565.0 with the archive held. Nearly all of
it is the model. The ITCH day file of 30 December, one run each way:

| Build | Size (bytes) | Archive CRC-32 | Compress ns/B | Decompress ns/B | Peak MiB, compressing | Peak MiB, decompressing |
|---|---|---|---|---|---|---|
| Archive held | 1,043,688,733 | `db4b8546` | 131.2 | 148.5 | 373.4 | 1,367.7 |
| Archive streamed | 1,043,688,733 | `db4b8546` | 131.6 | 149.4 | 373.4 | 373.4 |

On the 30 MB slice and the ITCH slice, interleaved with the build that
held the archive, the fastest of three runs each way:

| Codec | Archive held, ns/B | Archive streamed, ns/B |
|---|---|---|
| `mix9` | 418.5 / 531.3 | 418.8 / 527.0 |
| `words` | 356.2 / 435.6 | 360.0 / 438.3 |
| `words2` | 335.9 / 414.5 | 336.3 / 414.0 |
| `words3` | 389.6 / 463.4 | 387.7 / 458.3 |
| `words4` | 630.4 / 729.1 | 630.9 / 737.3 |
| `itch` | 133.9 / 149.6 | 133.9 / 150.7 |

`mix9` holds its archive as before. Its code is unchanged, so its 4 ns
difference shows the size of the noise. `words4` decompresses about 1%
slower, and the other word codecs, which run the same loop, no slower.

The decompressor for the benchmark, `include/` and `src/` at `0bcbe83`
with the note of the one-line build, zipped at deflate level 9, is
122,807 bytes. Built from those files by the note's line for GCC 13.3, it
restores `enwik9` from its `words4` archive exactly. In all, 143,193,451
bytes: 860,887 (0.60%) under
drt|lpaq9m's 144,054,338, which would place cpress 38th.

### Stage 11: codec 9, `words5`

Codec 9 is codec 8's model with its history tables made run tables: a
64-byte line holds four ways, each a slot or a group of four run entries,
and a context that has only gone one way is a run entry until it
branches. The tables but orders 1 and 2 are sized one by one, 1,232 MiB
in all at the largest level, 22; the match model's buffer is a quarter of
codec 8's; and the final mixer chooses its weights each bit by the
highest of orders 3 to 7 whose run the byte is still on, how often that
run was seen, and whether a second order's run is on it too
([docs/stages/stage-11.md](stages/stage-11.md), the design). The
prototype's rounds, the variants not kept among them, are in the brief.

Sizes, every round trip checked:

| File | `words5`, bytes | `words4`, bytes | Change |
|---|---|---|---|
| first 30 MB of `enwik8` | 5,848,580 | 5,686,639 | +2.85% |
| `enwik8` | 18,239,580 | 17,880,631 | +2.01% |
| `enwik9` | 143,931,048 | 143,070,644 | +0.60% |

`words5`'s level is set by the word stream, two bytes of table for each
of its bytes: 17 for the 30 MB slice, 19 for `enwik8` and 22 for
`enwik9`, where `words4` runs at 25 on all three. Orders 1 and 2 aside,
its tables are 38.5, 154 and 1,232 MiB there, where `words4`'s are 4,608
on all three: the larger the file, the less `words5` gives up.

`cpress-bench --cpu 2` on Windows 11, MSVC 19.51, the i9-12900K, the
machine otherwise quiet, 4 December 2026, built at `b6b6f15`. `enwik9`
is the faster of two runs each way, `enwik8` the fastest of three.

| File | Codec | Size (bytes) | Bits/byte | Archive CRC-32 | Compress ns/B | Decompress ns/B | Peak MiB | Large pages MiB |
|---|---|---|---|---|---|---|---|---|
| `enwik8` | `words5` | 18,239,580 | 1.459 | `d733b096` | 969.2 | 1,021.8 | 350.3 | 246.0 |
| `enwik9` | `words5` | 143,931,048 | 1.151 | `53196dfa` | 813.0 | 866.6 | 1,460.2 | 1,342.0 |

Earlier that night, two runs of each codec interleaved, `words4` (`main`
at `07905dc`) took 552.3 and 634.4 on `enwik9`: `words5` compresses 47%
and decompresses 37% more slowly. Against drt|lpaq9m's listed times, 868
and 898, it is 6.3% and 3.5% faster. The same day under WSL 2 with GCC
13.3, `enwik8` the same way: 877.2 and 968.9 ns a byte.

**Where the time goes.** In those runs `33cce5b`, which made the
final mixer's selection with branches, took 825.0 and 893.2 on
`enwik9`: 0.5% inside 898. On the 30 MB slice, interleaved runs:
- The selection costs about 6% against none, which makes other bytes:
  987 to 997 and 1,047 ns a byte. With branches, it asked each bit
  which orders' runs the byte was still on, an answer that changes from
  bit to bit. `b6b6f15` works out what each order would select once a
  nibble, since a run's count does not change inside one, and chooses
  each bit without branches: the same bytes, at 1,019 to 1,047 and
  1,073 to 1,084 against 1,056 to 1,062 and 1,107 to 1,140.
- Orders 1 and 2 in run tables cost about 4% in the prototype against
  slots, for 330 bytes less on the slice and 21 on `enwik9`: 1,100 to
  1,104 and 1,144 to 1,151 against 1,050 to 1,062 and 1,102 to 1,130.
  Codec 9 keeps them, as the design took them.

Codecs 3 and 5 to 8 are no slower: on the 30 MB slice, the fastest of
three runs each way, `33cce5b` interleaved with `main` at `07905dc`.
`b6b6f15` changes codec 9's code only.

| Codec | `07905dc`, ns/B | `33cce5b`, ns/B |
|---|---|---|
| `mix9` | 429.3 / 537.5 | 425.4 / 536.7 |
| `words` | 368.2 / 448.1 | 365.9 / 450.5 |
| `words2` | 343.9 / 424.9 | 344.4 / 422.5 |
| `words3` | 395.3 / 470.3 | 393.8 / 470.2 |
| `words4` | 641.8 / 739.8 | 635.9 / 733.3 |

The decompressor for the benchmark is built for text only: `include/`
and `src/` at `b6b6f15` without the sources of codecs 1, 2 and 4, with
the note of the one-line build, which defines `CPRESS_TEXT_ONLY`, zipped
with 7-Zip at deflate's strongest settings: 101,172 bytes. Built from
those files by the note's line for GCC 13.3, it restores `enwik9` from
its `words5` archive exactly. In all, 144,032,220 bytes: 22,118 (0.015%)
under drt|lpaq9m's 144,054,338, in less memory than its 1,542 MB.

**Faster since, the same archives.** After `v1.5`, codec 9 was profiled
by counting instructions exactly (callgrind, under WSL 2 with GCC 13.3,
decoding the first 4 MB of `enwik8`), since VTune's samples varied by about
12% from run to run on this machine. It ran 57.12 G instructions; at
`2958c32`, 45.68 G, with every archive of every codec unchanged:
- A run table compares a group's four keys at once, as the four 16-bit
  lanes of one word, and no longer searches twice or reads back a run
  it has just written: 57.12 to 52.03 G. Taking the line's first empty
  entry from the keys' live bits, before unpacking any count: 51.82 G.
  Readable forms of the same code: 51.75 G.
- The mixers' update with a decaying rate fits 32 bits exactly, with
  the error times the rate worked out once: 48.33 G.
- The state maps' update inlined at every call, where GCC and MSVC both
  kept it a call, eleven times a bit: 45.68 G.
- Each product of the mixers' dot product in 32 bits cost 0.5 G under
  GCC and was not kept.

Then `cpress-bench --cpu 2` on Windows, MSVC 19.51, the machine
otherwise quiet, 4 December 2026, `2958c32` interleaved with `v1.5`'s
`main` at `579e122`: the fastest of three runs on the 30 MB slice, two on
the ITCH slice and one on `enwik9`, every archive identical.

| Codec | File | `579e122`, ns/B | `2958c32`, ns/B |
|---|---|---|---|
| `mix6` | 30 MB slice | 340.3 / 364.3 | 338.5 / 362.9 |
| `mix9` | 30 MB slice | 417.9 / 524.1 | 418.8 / 525.8 |
| `words` | 30 MB slice | 361.8 / 439.7 | 352.3 / 437.4 |
| `words2` | 30 MB slice | 336.9 / 413.3 | 335.6 / 414.2 |
| `words3` | 30 MB slice | 384.8 / 463.4 | 382.9 / 458.7 |
| `words4` | 30 MB slice | 636.2 / 727.6 | 629.0 / 721.4 |
| `words5` | 30 MB slice | 1,002.7 / 1,050.4 | 910.1 / 963.6 |
| `itch` | ITCH slice | 133.0 / 150.0 | 132.6 / 150.6 |
| `words5` | `enwik9` | 799.6 / 852.5 | 724.7 / 788.6 |

`words5` is 9.4% faster compressing `enwik9` and 7.5% decompressing it,
in the same 1,459.7 MiB at most; `enwik8`, the fastest of three, 863.1
and 930.6. The other codecs share some of this code, and moved
by about 1% at most.

**Vector instructions for the mixers, measured and not kept (#38).**
Section 4 tells the story; these are its numbers. The plan was to build
for the processor at hand (`-march=native`, `/arch:AVX2`) and let the
compilers vectorise the mixers, with no intrinsics. GCC 13.3 vectorises
`mix` and `update` as they stand, and codec 9 ran 10.6% fewer
instructions (callgrind, the 4 MB slice). MSVC vectorised the update
loops only once they worked on local copies of the weights and the
inputs. Timed, every archive the same:

| Build | Against | Result |
|---|---|---|
| MSVC, `/arch:AVX2`, update loops on copies | MSVC at `bc54237` | `words5` compresses 5.6% slower (30 MB slice and `enwik9`); `words4` 9% slower |
| MSVC, `/arch:AVX2` alone | MSVC at `bc54237` | within 1% |
| GCC, `-march=native`, update loops on copies | GCC, `-march=native` | `words4` and `words5` 18 to 22% slower (4 MB slice) |
| GCC, `-march=native` alone | GCC at `bc54237` | `words5` 3% faster; `itch` 4 to 5% faster (first 100 MB of its slice); `words2` and `words3` decompress 4 to 5% slower; `words4` 2% slower |

GCC was timed under WSL 2, and the 30 MB slice unless noted otherwise.
The processor's counters show why, for MSVC. They were sampled with VTune
2026.0 in builds with symbols, while `words5` compressed and decompressed
the 4 MB slice:

| Counted | `bc54237` | `/arch:AVX2`, copies |
|---|---|---|
| Instructions | 120.7 G | 114.3 G |
| Cycles | 42.8 G | 45.2 G |
| Loads blocked, store forwarding failed | 325 M | 510 M |
| ...of them in the mixer | 58 M | 220 M |
| The mixer's cycles | 8.6 G | 11.1 G |

The mixer's blocked loads fall on the loop over the fresh copies and on
the copy back. The copy back took 1.3 G cycles for 0.01 G instructions.
At about a dozen cycles each, the 185 M more blocked loads come to the
2.4 G more cycles. The code was not waiting for memory. A miss in the
first-level cache stalled it for under a tenth of the cycles, and a
miss in the last level for 3%. It ran 2.8 instructions a cycle, so time
followed instructions, and vectorising alone saved few of them:
`/arch:AVX2` on the code as it stood ran 1% fewer. WSL 2 has no
counters, so GCC's loss was not traced. GCC's code makes the same
copies.

What was kept is smaller. The update loops' clamp became a function that
returns the weight by value, where `std::clamp` returns a reference.
MSVC then runs about 4% fewer instructions, with the same mispredicted
branches and the same blocked loads. GCC's code is neither faster nor
slower. On 5 December, `bc54237` interleaved with it on the same terms
as above, every archive identical:

| Codec | File | `bc54237`, ns/B | Clamp by value, ns/B |
|---|---|---|---|
| `mix6` | 30 MB slice | 338.9 / 362.8 | 331.5 / 348.9 |
| `mix9` | 30 MB slice | 415.9 / 524.7 | 417.8 / 518.3 |
| `words` | 30 MB slice | 353.3 / 435.9 | 354.6 / 433.5 |
| `words2` | 30 MB slice | 336.8 / 414.0 | 329.9 / 409.4 |
| `words3` | 30 MB slice | 382.7 / 458.0 | 380.0 / 451.9 |
| `words4` | 30 MB slice | 625.8 / 722.5 | 616.1 / 712.7 |
| `words5` | 30 MB slice | 907.3 / 969.2 | 877.6 / 943.2 |
| `itch` | ITCH slice | 132.6 / 149.8 | 130.6 / 149.7 |
| `words5` | `enwik9` | 722.2 / 788.5 | 705.7 / 765.9 |

`words5` compresses `enwik9` 2.3% faster and decompresses it 2.9%
faster, in the same 1,459.7 MiB.

**Two failed store forwards in the code as it stood.** The counters
also showed blocked loads in `bc54237` outside the copies, and two
places held most of them, both in MSVC's code:
- `Mixer::mix` kept its inputs for the update with `st_ = st`, which
  MSVC compiled to 16-byte loads of inputs the model had just stored 4
  bytes at a time. It now copies them one at a time in the loop that
  reads them.
- `table_keys`, which works out the history tables' keys, stayed a call.
  It stored the keys 8 bytes at a time, and the prefetches and the
  lookahead that called it loaded them back 16 bytes at a time. The
  samples counted these blocks under `RunTable::locate`. It is now
  always inlined.

Counted as before, `words5` compressing and decompressing the 4 MB
slice, with the clamp by value in every build:

| Counted | Clamp by value | Inputs copied one at a time | Keys inlined | Both |
|---|---|---|---|---|
| Instructions | 116.2 G | 112.6 G | 115.3 G | 111.8 G |
| Cycles | 42.8 to 43.6 G | 41.5 G | 42.2 to 42.5 G | 41.1 to 41.3 G |
| Loads blocked, store forwarding failed | 323 M | 228 M | 197 M | 98 M |

What blocks are left are spread out, 11 M or fewer in any one function.
Timed on 6 December on the same terms as above, the clamp by value
(`93ac01f`) interleaved with both changes, every archive identical:

| Codec | File | `93ac01f`, ns/B | Both, ns/B |
|---|---|---|---|
| `mix6` | 30 MB slice | 333.4 / 350.8 | 321.5 / 350.6 |
| `mix9` | 30 MB slice | 416.7 / 517.3 | 410.5 / 509.8 |
| `words` | 30 MB slice | 356.0 / 434.7 | 353.6 / 434.6 |
| `words2` | 30 MB slice | 331.9 / 412.4 | 330.4 / 410.0 |
| `words3` | 30 MB slice | 383.1 / 454.4 | 361.2 / 437.6 |
| `words4` | 30 MB slice | 620.5 / 721.5 | 585.0 / 692.4 |
| `words5` | 30 MB slice | 882.7 / 946.5 | 858.8 / 929.0 |
| `itch` | ITCH slice | 131.3 / 149.9 | 130.1 / 148.0 |
| `words5` | `enwik9` | 706.6 / 768.1 | 684.8 / 753.7 |

`words4` compresses 5.7% faster and decompresses 4.0% faster, `words3`
5.7% and 3.7%, and `words5` on `enwik9` 3.1% and 1.9%, in the same
1,459.7 MiB. GCC, interleaved the same way under WSL 2, the fastest of
three on the 30 MB slice and on the first 100 MB of the ITCH slice: every
text codec within about 3% either way, the noise of these runs, and
`itch` 3.9% faster compressing and 5.0% decompressing.

**`enwik8` again, every codec at one commit.** Section 8's figure had
each of cpress's codecs timed by its own stage, at its own commit. On 6
December, after the changes above, all seven were timed in one sitting
the way stage 6's was: `cpress-bench --codec <codec> --cpu 2 --repeat 3
corpus/enwik8`, GCC 13.3 under WSL 2, at `5f01627`, every archive the
size it was. The numbers are section 8's table. `words5` moved most,
from 877.2 / 968.9 ns/B to 737.8 / 822.6, the run tables' work above;
`mix9` went from 454.9 / 575.7 to 410.4 / 528.6. `mix6`, `words2` and
`words3` compressed 1.5 to 3% slower than in their own stages' sittings,
within what sittings on different days differ by.
The README's speeds on `enwik9` are from the same night, MSVC 19.51,
one run each at `5f01627`: `words4` 495.8 / 581.7 ns/B (544.9 / 620.8
at stage 10), `words5` the 684.8 / 753.7 above, the same archives.

**The run tables again (#39).** After `2958c32` the run tables were
still about a third of codec 9's cycles under MSVC, spread over the
search of a line, its address and the reading and writing of entries.
Three changes keep the same archives:
- settling a run uses the entry `select()` read, since nothing but the
  scratch slot is written between one `select()` and the next, and a run
  seen again writes only its count;
- `run_count()` has no branch: `select()` sets the count to 0 when it
  selects a slot;
- `coded_nibble()` compares each node with the state one 1 makes, where
  it looked up the node's count of 1s.

Codec 9 decoding the 4 MB slice ran 2.0% fewer instructions under GCC
(callgrind, 45.35 G to 44.44 G); under MSVC 1.6% fewer, with 3.5% fewer
mispredicted branches (VTune). On 6 December, `cpress-bench --codec
words5 --cpu 2` on the 30 MB slice, `main` at `26565f4` interleaved with
the change, the fastest of three, every archive identical:

| Build | `26565f4`, ns/B | The change, ns/B |
|---|---|---|
| MSVC 19.51 | 850.1 / 921.8 | 825.5 / 899.6 |
| GCC 13.3, under WSL 2 | 778.1 / 860.3 | 748.7 / 842.7 |

That is 2.4 to 3.8% each way. Tried and not kept: the search gathering
its matches without a multiply per way, fewer instructions in the search
but more in all once GCC stopped inlining `select()`; `select()` always
inlined, more again; and the weakest entry chosen without branches,
fewer mispredicted branches but about 2% more instructions under MSVC.
What remains is spread thin, and the larger changes, both nibbles from
one address (#19) or a different layout of a group, move entries or
keys, and so would change codec 9's archives: they need a new codec.

### After `v1.5`: the Silesia corpus

Every file before this was text or ITCH. The Silesia corpus (Sebastian
Deorowicz, 2003) is twelve files of other kinds: English and Polish text,
a dictionary, XML, source code, a chemical database, executables, a
database of records, a star catalogue and two medical images. Sizes only,
`cpress-bench` on Windows 11, MSVC 19.51, 4 December 2026, every round
trip checked; codecs 1 to 9 are frozen, so any build since `v1.5` makes
the same bytes. The others under WSL 2: XZ Utils 5.4.5, zstd 1.5.5 with
`--ultra -22`, and 7-Zip 23.01's PPMd at order 8 with 1 GB, as 7z
archives. In bold, the smallest of each row.

| File | Bytes | `mix9` | `words2` | `words4` | `words5` | PPMd | `xz -9e` | `zstd -22` |
|---|---|---|---|---|---|---|---|---|
| `dickens` | 10,192,446 | 2,176,727 | 2,136,012 | **2,071,772** | 2,108,131 | 2,272,532 | 2,831,212 | 2,849,388 |
| `mozilla` | 51,220,480 | 13,586,409 | 13,629,249 | **12,753,560** | 12,942,870 | 15,976,609 | 13,376,240 | 14,967,875 |
| `mr` | 9,970,564 | 2,217,867 | 2,227,948 | **2,169,628** | 2,172,902 | 2,311,248 | 2,751,892 | 3,105,773 |
| `nci` | 33,553,445 | 1,520,942 | 1,467,082 | **1,325,351** | 1,359,990 | 2,191,135 | 1,449,272 | 1,615,446 |
| `ooffice` | 6,152,192 | 2,262,236 | 2,291,719 | 2,185,464 | 2,229,920 | **2,096,638** | 2,427,224 | 2,598,838 |
| `osdb` | 10,085,684 | 2,361,752 | 2,379,767 | **2,241,003** | 2,256,705 | 2,374,616 | 2,844,556 | 3,098,446 |
| `reymont` | 6,627,202 | 1,007,123 | 1,000,888 | **943,411** | 953,387 | 1,071,826 | 1,315,592 | 1,347,616 |
| `samba` | 21,606,400 | 3,176,325 | 3,200,719 | **3,036,595** | 3,101,118 | 3,985,791 | 3,739,524 | 3,877,354 |
| `sao` | 7,251,944 | 4,471,224 | 4,535,215 | 4,470,896 | 4,495,247 | 4,774,495 | **4,425,664** | 5,000,515 |
| `webster` | 41,458,703 | 5,995,804 | 5,867,271 | **5,484,464** | 5,564,084 | 6,396,393 | 8,368,672 | 8,458,306 |
| `x-ray` | 8,474,240 | 3,739,536 | 3,764,188 | **3,689,721** | 3,716,114 | 3,850,924 | 4,491,264 | 5,155,752 |
| `xml` | 5,345,280 | 341,114 | 329,692 | **309,681** | 327,807 | 436,490 | 434,892 | 453,217 |
| In all | 211,938,580 | 42,857,059 | 42,829,750 | **40,681,546** | 41,228,275 | 47,738,697 | 48,456,004 | 52,528,526 |

`words4` is cpress's smallest on every file. `words5` is 1.3% larger in
all, in 184 to 344 MiB at its peak against `words4`'s 5,433, and `mix9`
and `words2` 5.3%. The word codecs lose little on files that are not
text: on the executables, the images and the records, `words4` is 0.0
to 6.1% under `mix9`.

Two files go to programs of another kind. `sao` is a catalogue of
fixed-size binary records, which `xz` makes 1.0% smaller: what predicts
a byte there is the same byte one record back, and no cpress model looks
there. `ooffice` is x86 code, which PPMd makes 4.2% smaller: the larger
PAQ-family programs rewrite a call's relative address as an absolute one
before modelling, so that calls to one function look alike, and cpress
does not. Neither is planned: cpress's two targets are text and market
data.

### After `v1.5`: `words5` the default

Until `v1.5` the codec used when none is named was `mix9`, codec 3, the
design of stage 3. It is now `words5`, codec 9: 13% smaller on `enwik9`
and 3.8% on the Silesia corpus, in at most 1,460 MiB, at about twice
`mix9`'s time. Only on small files does `mix9` stay ahead, while
`words5`'s tables are still learning. The first bytes of `enwik8`, `cpress
c --codec`, on Windows:

| First bytes of `enwik8` | `mix9` | `words5` | Change |
|---|---|---|---|
| 0 | 25 | 97 | +72 bytes |
| 1,000 | 338 | 399 | +18% |
| 100,000 | 27,005 | 28,470 | +5.4% |
| 300,000 | 73,752 | 75,845 | +2.8% |
| 1,000,000 | 229,082 | 226,444 | −1.2% |
| 3,000,000 | 664,109 | 650,970 | −2.0% |

What is lost below 1 MB is a few kilobytes at most, against megabytes
gained on large files, so the default is one codec and not a rule by
size. An archive names its codec, so every archive made before decodes
as it did.

### Stage 12: readability, the same archives

Stage 12 gave codec 9 a model of its own (section 7) and froze the old
one as code. Every archive is as it was: `ctest`, and every codec's
archive of real data against `docs/checksums.md`. Every codec was timed
at the stage's end against its start, `6cf50f7`, with `cpress-bench
--cpu 2` on the 30 MB slice (`itch`: 100,000 messages), interleaved,
the fastest of three, or of five (5) where three was more than 1%
slower; ns a byte, compressing / decompressing:

| Codec | MSVC 19.51, before | after | GCC 13.3, before | after |
|---|---|---|---|---|
| `order0` | 31.4 / 42.6 | 31.5 / 42.4 | 26.5 / 30.7 | 25.3 / 31.4 (5) |
| `mix6` | 310.4 / 332.5 | 303.1 / 328.8 | 352.9 / 353.3 | 353.3 / 353.9 |
| `mix9` | 397.4 / 494.1 | 400.1 / 498.4 (5) | 397.1 / 517.0 | 397.4 / 513.4 (5) |
| `itch` | 120.2 / 139.8 | 119.1 / 137.4 | 115.3 / 129.8 | 122.4 / 133.5 (5) |
| `words` | 345.8 / 421.2 | 337.5 / 418.4 | 362.1 / 454.1 | 361.6 / 450.2 |
| `words2` | 316.2 / 395.9 | 318.8 / 398.8 | 339.3 / 442.9 | 343.0 / 448.0 (5) |
| `words3` | 344.3 / 418.0 | 341.9 / 419.3 | 381.8 / 498.0 | 385.5 / 491.2 |
| `words4` | 565.0 / 665.0 | 559.3 / 654.0 | 614.7 / 778.7 | 632.8 / 788.7 (5) |
| `words5` | 809.4 / 881.9 | 809.5 / 873.6 | 747.0 / 808.2 | 732.0 / 813.4 |

`words5` is within 1% under both compilers, and no frozen codec is more
than 1% slower under MSVC. Under GCC, `itch` compresses 6.1% slower: its
helpers, in a file of their own now, are inlined at every call where
they were inlined at some before, when the text models had used up
GCC's growth limit for the file they shared. `words4` is 3.0% slower
compressing, `order0` 2.3% decompressing, `words2` 1.1 to 1.2% both
ways. The frozen codecs' limit is 3% under MSVC, whose numbers are the
ones published (`docs/style.md`).

`enwik9` with `words5`, MSVC, the same archive: 650.2 ns a byte
compressing and 728.2 decompressing. The decompressor for the
benchmark now holds codec 9 only: its source zips to 88,813 bytes, so
the total is 144,019,861.

### After `v1.6`: the word counts' memory

To choose its dictionary, a word codec first counts every distinct word
of the input, in memory that grows with them (#58). The counts were a
`std::unordered_map` of strings; they are now packed records and a hash
table of 8-byte slots (`src/text/word_counts.hpp`), with the same words
chosen and so the same archives. Peak private memory of the counting
alone, before the model is allocated, MSVC 19.52:

| Input | Before, MiB | After, MiB |
|---|---|---|
| `enwik8` | 33 | 16 |
| 54 MB of random 8-letter words | 512 | 166 |
| 108 MB of the same | 1,021 | 328 |
| 200 MB of base64, in lines of 76 | 71 | 24 |

That is about 3 bytes for each input byte in the worst of these, where it
was 10. A limit would mean dropping words, which changes archives, so it
waits for a new codec.

The word transform alone on the 30 MB slice, ns a byte, before and after:
counting 6.9 and 6.2 under MSVC, 7.8 and 5.4 under GCC 13.3; writing the
stream and undoing it are the same within 2.5%.

### Stage 13: any file, codec 10

Not yet frozen: `words6` at `424318a`, 25 December 2026, i9-12900K,
Windows 11, `cpress-bench --cpu 2`, one program at a time on a quiet
machine, every round trip checked. On `enwik9` the two codecs took turns,
two runs each, and the faster is given; the other files ran once. Speeds
are ns a byte, compressing / decompressing.

| `enwik9` | Bytes | MSVC 19.52 | GCC 13.3, WSL 2 |
|---|---|---|---|
| `words5` | 143,931,048 | 668.2 / 755.0 | 630.7 / 730.1 |
| `words6` | 142,116,313 | 664.1 / 751.1 | 645.2 / 750.1 |
| Change | −1.3% | −0.6% / −0.5% | +2.3% / +2.7% |

With the zipped decompressor, 116,615 bytes, `words6`'s total is
142,232,928. Decompressing, it peaks at 1,454 MiB (1,525 MB) as the
benchmark's build, GCC with `-O2`, and at 1,457 MiB (1,527 MB) under MSVC.

The Silesia corpus, under MSVC, and `words6`'s peak memory:

| File | `words5` | `words6` | Change | `words5` ns | `words6` ns | Peak, MiB |
|---|---|---|---|---|---|---|
| `dickens` | 2,108,131 | 2,072,466 | −1.7% | 795 / 864 | 730 / 813 | 267 |
| `mozilla` | 12,942,870 | 11,532,141 | −10.9% | 1127 / 1238 | 925 / 1039 | 821 |
| `mr` | 2,172,902 | 2,160,587 | −0.6% | 800 / 866 | 728 / 801 | 265 |
| `nci` | 1,359,990 | 1,184,521 | −12.9% | 272 / 284 | 268 / 279 | 506 |
| `ooffice` | 2,229,920 | 1,654,443 | −25.8% | 1464 / 1607 | 1184 / 1327 | 265 |
| `osdb` | 2,256,705 | 2,150,551 | −4.7% | 989 / 1112 | 863 / 978 | 265 |
| `reymont` | 953,387 | 904,725 | −5.1% | 904 / 980 | 877 / 946 | 267 |
| `samba` | 3,101,118 | 2,927,889 | −5.6% | 679 / 738 | 637 / 689 | 352 |
| `sao` | 4,495,247 | 3,790,237 | −15.7% | 1775 / 1980 | 1387 / 1589 | 265 |
| `webster` | 5,564,084 | 5,413,801 | −2.7% | 720 / 797 | 706 / 775 | 508 |
| `x-ray` | 3,716,114 | 3,633,654 | −2.2% | 1448 / 1598 | 1137 / 1257 | 265 |
| `xml` | 327,807 | 296,004 | −9.7% | 399 / 424 | 345 / 365 | 226 |
| In all | 41,228,275 | 37,721,019 | −8.5% | | | |

Every file is smaller and faster both ways. `enwik8` is 17,763,674 bytes
against 18,239,580, at 753 / 857 ns against 792 / 882. `words6` gives an
input more table than `words5` does, up to the size where both have the
largest: 830 MiB for `enwik8` against 349.

**Files it was not tuned on.** 525 files of a Windows 11 machine and its
installed programs, 35 each of 15 kinds, up to 16 MB each and 352 MB in
all: every one decoded exactly, in 127,735,227 bytes against `words5`'s
144,475,972 (−11.6%). Every kind is smaller in all, from 2.8% (packed web
resources) to 28.2% (.NET metadata); programs by 22.6%, source code by
7.9%. Nine files are larger, by at most 6 bytes.

## References

1. Matt Mahoney, *Data Compression Explained*, Dell, 2010–2012; last
   updated 15 April 2013. <https://mattmahoney.net/dc/dce.html>
2. Matt Mahoney, *Large Text Compression Benchmark*, updated 17 November
   2026. <https://mattmahoney.net/dc/text.html>. lpaq1 by Matt Mahoney,
   24 July 2007, GPL: <https://mattmahoney.net/dc/#lpaq>
3. C. E. Shannon, "A Mathematical Theory of Communication", *Bell System
   Technical Journal* 27, 1948.
4. I. H. Witten, R. M. Neal and J. G. Cleary, "Arithmetic Coding for Data
   Compression", *Communications of the ACM* 30(6), 1987.
5. Matt Mahoney, "Adaptive Weighing of Context Models for Lossless Data
   Compression", Florida Tech. Technical Report CS-2005-16, 2005.
   <https://mattmahoney.net/dc/cs200516.pdf>
6. Nasdaq, *Nasdaq TotalView-ITCH 5.0* specification.
   <https://www.nasdaqtrader.com/content/technicalsupport/specifications/dataproducts/NQTVITCHspecification.pdf>.
   The day files: <https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/>
7. Byron Knoll, cmix. <https://www.byronknoll.com/cmix.html>
8. P. Skibiński, Sz. Grabowski and S. Deorowicz, "Revisiting
   dictionary-based compression", *Software: Practice and Experience*
   35(15), 1455–1476, 2005. <https://doi.org/10.1002/spe.678>
9. Mathieu Chartier, mcm, GPL-3.0. <https://github.com/mathieuchartier/mcm>;
   version 0.83 is commit `02b4e7d`, 5 April 2015, and its dictionary
   came in the commits of 15 to 29 March 2015 before it.
10. Fabrice Bellard, NNCP: lossless data compression with neural networks.
    <https://bellard.org/nncp/>. The `enwik9` result is its table's row
    for the version of 21 October 2023.
11. G. Delétang, A. Ruoss, P.-A. Duquenne, E. Catt, T. Genewein,
    C. Mattern, J. Grau-Moya, L. K. Wenliang, M. Aitchison, L. Orseau,
    M. Hutter and J. Veness, "Language Modeling Is Compression",
    arXiv:2309.10668, 2023, revised 2024, Table 1.
    <https://arxiv.org/abs/2309.10668>
