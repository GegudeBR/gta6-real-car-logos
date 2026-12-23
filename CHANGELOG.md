# Changelog

## 1.9
- Stanier 55 (`stanier55`, Ford Fairlane): the "Fairlane" script on the trunk is centered over the lock again (it sat about 8 cm to the right), also on the 3 damaged trunks.
- Sandking XT (`sandkingxt`, Ford F-250): the tailgate F-250 letters are clean. The tailgate strip used one image cell per letter of the old SANDKING XT, which cut our F-250 into shifted slices (dot next to the F, doubled 2, line between 5 and 0).
- Also in this version, from 1.8:
  - Motorbike brand stickers redone (they were not in the liveries): DUCATI instead of PRINCIPE on the Panigale V2 (`alvinov1`), Ducati shield instead of the Nagasaki star on the Panigale 1199 (`carbonrs`), HONDA and the Honda wing instead of DINKA (`double`, `enduro`, `verus`), Harley-Davidson bar and shield instead of Western, the Night Rod daggers and Liberty City Cycles, Yamaha tuning forks, KTM, and the model names (CBR600RR, GSX-R1000, RAPTOR 700, ZUMA, YZ450F, BREAKOUT, STREETFIGHTER, OUTLANDER...). 32 stickers.
  - Motorbikes: the right brand when you get on (Suzuki on the GSX-R1000 instead of Nagasaki, Ducati, Yamaha, KTM, Honda, Harley-Davidson).
  - Panigale 1199 (`carbonrs`): the PANIGALE sticker is no longer cut.
  - The installer runs again without the Visual C++ runtime (the 1.7 installer needed it).
- VIctory Suspect: empty its `dstorage` cache folder after installing (see the README).
- Linux / PengVIn: native Linux mod (`linux/`, PengVIn mod ABI 1.6) that applies the same `.carpatch` files in memory through PengVIn's file watcher and VFS overrides; build, patch-generation and packaging scripts in `scripts/pengvin/`. Grown parts read through BCPACK-compressed blocks stay original until PengVIn exposes a raw-source hook.

## 1.8
- Motorbike brand stickers redone (they were not in the liveries): DUCATI instead of PRINCIPE on the Panigale V2 (`alvinov1`), Ducati shield instead of the Nagasaki star on the Panigale 1199 (`carbonrs`), HONDA and the Honda wing instead of DINKA (`double`, `enduro`, `verus`), Harley-Davidson bar and shield instead of Western, the Night Rod daggers and Liberty City Cycles, Yamaha tuning forks, KTM, and the model names (CBR600RR, GSX-R1000, RAPTOR 700, ZUMA, YZ450F, BREAKOUT, STREETFIGHTER, OUTLANDER...). 32 stickers.
- Motorbikes: the right brand when you get on (Suzuki on the GSX-R1000 instead of Nagasaki, Ducati, Yamaha, KTM, Honda, Harley-Davidson).
- Panigale 1199 (`carbonrs`): the PANIGALE sticker is no longer cut.
- The installer runs again without the Visual C++ runtime (the 1.7 installer needed it).
- VIctory Suspect: empty its `dstorage` cache folder after installing (see the README).

## 1.7
- Motorbikes: real badges on motorbikes and quads, also on every livery, and real names on 18 of them (Ducati, BMW, Honda, Yamaha, KTM, Suzuki, Harley-Davidson, Vespa, Can-Am). "107 Milwaukee-Eight" badge on the Road King.
- Vans: Chevrolet Express (`burrito`) letters sit on the paint, without the dark plate; '74 Ford Econoline (`youga2`) with FORD letters, "Econoline 100" script and Ford steering wheel.
- Testers' feedback on about 40 cars: silver Skyline badge, bigger Mercedes stars (Schafter), Maybach 6 (`schutzen`), Taurus, Malibu, Impala SS, Buick Skylark and more; their names in the 13 languages.
- Steering wheels: no more smooth patch on the hub. The Suburban LTZ (`granger3600lx`) keeps its original wheel.
- VIctory Suspect keeps a cache of the game files: after installing, empty its `dstorage` cache folder (see the README).

## 1.6
- Wheels, brake calipers, seats, engine covers and moulded texts now carry the real brands. 538 game images redrawn.
- Dodge Ram (`bison`, `bison4`, `bison900` and their beds) and Charger (`buffalo`): ram's head shield.
- Peterbilt trucks (`phantom3`, `rubble`, `mb210`): red Peterbilt oval, also on damaged panels.
- Mustang GT (`dominator`): new outlined GT badge on the fenders, gas cap badge on the boot.
- Steering wheels: no more old badge under the new one on `coquette2`, `stanier55`, `dominatorclassic`, `dominatorbuggy` and `blista2`.
- '55 Fairlane: the FORD letters no longer touch the "Fairlane" script on the boot.
- F12berlinetta: smaller horse in the grille.
- Loader: patches no longer crowd the memory next to the game, which could drop Suspect to 5 frames a second. More room for patches.

## 1.5
- Badges on doors, bonnets and boots are now fixed to the panel. On the Durango SRT 392 (`gresleyxt`), the door badge flew off when the door opened. The same mistake is corrected on 149 vehicles.
- Badges no longer take the colour of the livery, which could hide them. 137 vehicles corrected.
- Durango SRT 392 (`gresleyxt`): new "392 HEMI" badge on the front doors.
- '55 Fairlane (`stanier55`): Ford crest and "Fairlane" script on the bonnet.
- Ferrari F12berlinetta (`carbonizzare`): the front and wing badges have the exact shape of the original ones.
- Bugatti Divo (`thrax`) and Lincoln Mark VIII (`arcturus`): the old badge no longer shows around the new one.

## 1.4
- Real badges on 148 steering wheels.
- Jugular (`jugular`): now a Jaguar XE SV Project 8, as its shape suggests. It was a BMW M5 Competition.
- Suburban (`granger`): the side and rear badges no longer say "Granger". Side, rear and engine badges redone on 37 models and parts.
- Drafter (`drafter`) is now an Audi S5 Coupe, and the Audi S4 (`tailgater2`) has its S4 badge.
- Badge and lettering sizes corrected on about 15 vehicles, so that the old badge no longer shows behind.
- Mitsubishi Eclipse (`penumbra`): the engine cover logos no longer poke through the bonnet.
- Loader: the game is recognised by its content and no longer by its file name, also when the launcher maps it before the mods. This adds Bandaid and LMB.
- 1.3 was never released.

## 1.2
- 34 more vehicles: Cadillac, Buick, Rolls-Royce, Bentley, Lincoln, Jeep, Hummer, Chrysler, AMC, Oldsmobile, Mercury, Lexus, Infiniti, Mitsubishi, Volkswagen, Pininfarina, Italdesign. 149 vehicles now show their real name.
- Mercedes-AMG G 63 (`dubsta`): the star now has real depth, and the spare wheel cover has the star too.
- Real badges on many tuning parts (bonnets, roofs, intakes) and on many damaged panels.
- Badges are now attached to the right part of the car. This targets the missing front badge of the Ford E-350 Van (`rumpo`) and affects about 50 other vehicles and parts.

## 1.1
- 115 vehicles show their real name, in the 13 game languages.

## 1.0
- Real badges on the cars, traffic included.
- Installer and uninstaller. No game file is modified.
