Just Cause 2 on Switch 2 - made from your own copy of the game. Keep this folder to yourself.

INSTALL
 1. Copy the folder "switch" to the root of the SD card, so that the card has /switch/jc2/jc2.nro (about 5 GB).
 2. Start any installed game while holding R: the homebrew menu opens with a full game's memory. The album does not give enough.
 3. Choose JC2.
 If it does not start, it shows the reason on the screen; the whole story is in jc2.log.

The first start and the first minutes in each new area may stutter while graphics programs are prepared. They are kept in user/.

CONTROLS   A, B, X and Y do what the pictures in the game say: press the button with the same letter. L R = bumpers, ZL ZR = triggers,
           + = Start, - = Back. For the places of an Xbox pad instead (lower button = A), set JC2_BUTTONS = position in jc2.ini.
MOTION     Turn the console, the right Joy-Con or the Pro Controller, and the camera turns with it, while you play and not in menus.
           To move your hands without turning the camera, rest a finger on the screen, or hold SL or SR on a Joy-Con that is taken off.
           jc2.ini: JC2_GYRO = always, aim (only while you aim) or off; JC2_GYRO_YAW and JC2_GYRO_PITCH set the speed.
           If the camera drifts, lay the controller down for three seconds: it then learns what "still" is.
MOUSE      Take the Joy-Con 2 off, set one down on its long side on a table, as for the console's own mouse mode, and slide it: the
           camera follows. L R ZL ZR and all other buttons and sticks work on, so you aim and shoot as usual. Pick it up and it is
           an ordinary controller again after a moment. Glass and shiny tables may not work.
           jc2.ini: JC2_MOUSE = on or off; JC2_MOUSE_YAW and JC2_MOUSE_PITCH set the speed; JC2_MOUSE_HAND = either, left or right.
           If it does not react, try JC2_MOUSE = loose and keep jc2.log: the lines with "input:" tell what the sensors reported.
           An older jc2.ini works too: what is missing in it has the values named first here. JC2_SWAP_AB no longer means anything.
SETTINGS   jc2.ini has one line of graphics options for handheld and one for docked, with an explanation. Docking or undocking while
           you play changes the resolution at once; shadows, SSAO and edge smoothing change with the next start.
SAVES      are in user/ (Documents and cloud). Copy that folder to keep them safe. Do not remove it when you update the program.
UPDATE     replace jc2.nro, jc2.ini and known.bin (graphics programs to prepare in advance), and delete pipelines.bin if there is one next to
           jc2.nro. Leave the folder user as it is.
CRASH      if the game ends by itself within two minutes, start it again: it then leaves out the motion sensor, the mouse and the newer ways of
           drawing, and the time after that also the graphics data that earlier play has saved (it stutters more then). To have everything
           back, delete user/starts.txt. Please keep jc2.log, user/trace.log and the folder logs.

RESOLUTION The game starts at 1920x1080 handheld and 2560x1440 docked. When the graphics chip cannot finish 60 frames per second it
           goes down in steps, to 1280x720 and 1600x900 at the lowest, and back up when there is room; you may see a short hitch.
           jc2.ini can turn this off (JC2_ADAPT).

IF SOMETHING GOES WRONG
 The file jc2.log tells what happened in the last run, jc2_previous.log in the one before. After a crash keep it before you start
 the game twice. The lines with "frame" give the time per frame: 16.7 ms is 60 frames per second,
 and "GPU" is the graphics chip's part of it. If the picture freezes, wait half a minute before you close the game: the log then
 lists what it was doing.
