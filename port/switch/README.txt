Just Cause 2 on Switch 2 - made from your own copy of the game. Keep this folder to yourself.

INSTALL
 1. Copy the folder "switch" to the root of the SD card, so that the card has /switch/jc2/jc2.nro (about 5 GB).
 2. Start any installed game while holding R: the homebrew menu opens with a full game's memory. The album does not give enough.
 3. Choose JC2.
 If it does not start, it shows the reason on the screen; the whole story is in jc2.log.

The first start and the first minutes in each new area may stutter while graphics programs are prepared. They are kept in user/.

CONTROLS   by position, as on an Xbox pad: lower button = A, right = B, left = X, upper = Y; L R = bumpers, ZL ZR = triggers,
           + = Start, - = Back. To follow the Nintendo labels instead, set JC2_SWAP_AB = 1 in jc2.ini.
           The pictures of buttons in the game are those of the Xbox pad.
SETTINGS   jc2.ini has one line of graphics options for handheld and one for docked, with an explanation. Docking or undocking while
           you play changes the resolution at once; shadows, SSAO and edge smoothing change with the next start.
SAVES      are in user/ (Documents and cloud). Copy that folder to keep them safe. Do not remove it when you update the program.
UPDATE     replace jc2.nro only.

RESOLUTION The game starts at 1920x1080 handheld and 2560x1440 docked. When the graphics chip cannot finish 60 frames per second it
           goes down in steps, to 1280x720 and 1920x1080 at the lowest, and back up when there is room; you may see a short hitch.
           jc2.ini can turn this off (JC2_ADAPT).

IF SOMETHING GOES WRONG
 The file jc2.log tells what happened in the last run, jc2_previous.log in the one before. After a crash keep it before you start
 the game twice. The lines with "frame" give the time per frame: 16.7 ms is 60 frames per second,
 and "GPU" is the graphics chip's part of it. If the picture freezes, wait half a minute before you close the game: the log then
 lists what it was doing.
