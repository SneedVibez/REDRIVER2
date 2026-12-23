# REDRIVER2 with Driver 1 cities and cars

This is a fork of [OpenDriver2/REDRIVER2](https://github.com/OpenDriver2/REDRIVER2), the reverse-engineered Driver 2. It adds two things:

- **Driver 1 cities and cars in "Take a Ride"**
- **Experimental improvements to car damage**

It is not an official version. Please report problems with these additions here and not to the OpenDriver2 team.

### Driver 1 in Take a Ride
- Miami, San Francisco, Los Angeles and New York, with all 17 Driver 1 player cars
- They run in the Driver 2 engine, with its handling, damage, traffic, police and pedestrians
- You can get out of the car, and take cars from the traffic
- **Driver 1 missions are not included.** Only free driving works

How to set it up:
1. Build this fork and install Driver 2 as described in the [Installation Instructions](https://github.com/OpenDriver2/REDRIVER2/wiki/Installation-instructions) of the original project. Ready-made downloads of the original project don't have these additions
2. Copy the contents of your own Playstation Driver 1 disc to a folder named `DRIVER1`, next to the game executable and the `DRIVER2` folder. `DRIVER1\LEVELS\MIAMI.LEV` should exist then
3. In the game choose **Take a Ride**, and then **Driver 1** at the end of the city list

You need both games, and no game files are included here. It was only tested on Windows (32-bit build) with the European disc of Driver 1 (SLES-01816).

### Improved car damage (experimental)
- Dents appear where the car was hit, and get deeper with more hits. In the original game a whole section of the car is deformed at once
- Works in the cities of both games
- Only the look is changed. Damage amounts and handling are the same

It's on by default. To get the original look, set `improvedDamage=0` in the `[game]` section of `config.ini`.

---

*The original REDRIVER2 readme is below. Its build status and links are for the original project.*

# REDRIVER2 (Reverse-Engineered Driver 2)
[![Build status (Master)](https://ci.appveyor.com/api/projects/status/p3smpt14elwlpcad/branch/master?svg=true)](https://ci.appveyor.com/project/SoapyMan/redriver2/branch/master)

Windows

![](https://i.ibb.co/2q1pp06/red2.png)

Web Browser

![](https://i.ibb.co/JxfC5xX/aaa.png)

Playstation

![](https://i.ibb.co/ydLsK9z/aaa.png)

### Information
- This is an original game - it was carefully and completely disassembled and translated from MIPS back to C (except Memory Card menu) - ***no emulation involved***
- Game has been *significantly improved over the original Playstation version*, original bugs were fixed and completed some unfinished gameplay aspects
- It now runs on Windows, Linux and soon to be on the other platforms (including backport to Playstation) and utilizes [Psy-X (Psy-Cross) (formely extended TOMB5 emulator)](https://github.com/OpenDriver2/REDRIVER2/tree/master/src_rebuild/PsyX) as a layer for porting from Playstation
- Basic modding support - with textures and models replacement provided with [OpenDriver2Tools](https://github.com/OpenDriver2/OpenDriver2Tools)

### How is it done?
- All information (variables, types and function names) have been obtained from debugging symbols (.SYM), driver_psx_level and DLE
- Ghidra project (based on Italian SYM) to deal with overlays, simple code complex branching - semi-auto decompilation
- IDB based on Spanish SYM when dealing with things Ghidra can't handle properly - manual decompilation (mostly GTE code)

History:
- Feb 19, 2019 - created skeleton, one year long preparations
- Mar 28, 2020 - started work on reimplementing the game, game intro running
- Sep 19, 2020 - reimplementing game complete - game is fully playable
- Jan 15, 2021 - refactoring complete

### How to use
See [Wiki/Installation Instructions](https://github.com/OpenDriver2/REDRIVER2/wiki/Installation-instructions)

### How can I contribute?
See [Contributing to project](https://github.com/OpenDriver2/REDRIVER2/wiki/Contributing-to-project) page

### Credits
- **SoapyMan** - lead reverse engineer and programmer
- **Fireboyd78** - code refactoring and improvements
- **Krishty, someone972** - early formats decoding
- **Gh0stBlade** - HLE Emulator code used as a base for Psy-Cross [(link)](https://github.com/TOMB5/TOMB5/tree/master/EMULATOR)
- **Ben Lincoln** - [This Dust Remembers What It Once Was](https://www.beneaththewaves.net/Software/This_Dust_Remembers_What_It_Once_Was.html) (*TDR*)
- **Stohrendorf** - [Symdump](https://github.com/stohrendorf/symdump) utility
