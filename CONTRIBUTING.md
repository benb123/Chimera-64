# Contributing

Thank you for wanting to help!

## The idea

Chimera-64 is meant to be **one solid platform**: a program written for it should run on every board. So one maintainer, GeekyOneProductions, decides what goes in and where the project is going. A good idea can still be turned down because it doesn't fit, or because it would make existing programs behave differently.

## Before you start

- **A bug?** Open an issue. Say which firmware and board revision you have, your C64 model (PAL or NTSC), the boot menu's settings, and how to make it happen.
- **A new feature, or anything that programs can see** (registers, memory, timing)? Open an issue first, before you write it.
- **A small fix?** Just send a pull request.

## Pull requests

- One subject at a time.
- Say what you tested, and on which hardware. Timing problems often show only on a real C64.
- A fix for a timing bug should come with a small test program that shows it.
- Never include ROM images, or code whose licence you don't know. If you used someone else's code, say where it's from and under which licence.

## Your licence

You keep the copyright on your work. By contributing you license it as the project does: the GNU GPL, version 3 or later, for the firmware and tools, and MIT for the hardware files.

Add a line to each commit to confirm that you have the right to do that (`git commit -s` writes it for you):

```
Signed-off-by: Your Name <your@email>
```

It means that you agree to the [Developer Certificate of Origin](https://developercertificate.org/). A name you're known by is fine, and so is GitHub's private email address.
