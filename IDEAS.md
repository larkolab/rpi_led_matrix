# Next project ideas: Pi camera + LED matrix

Hardware: the same Pi 4 + 64×32 panel, plus a Pi camera.

## Before starting

- **Cable:** the camera ribbon plugs into the Pi's CSI connector, under the Adafruit HAT. Check it can pass through or around the HAT.
- **CPU:** the matrix driver uses about 1 core, which leaves 3 for the camera. Process images at low resolution (e.g. 160×120 or 320×240); the panel is only 64×32 anyway.
- **Software:** probably `picamera2`/libcamera for capture, with OpenCV or MediaPipe for vision. Either use the matrix library's Python bindings, or keep the C++ renderer and feed it data, e.g. from a small Python vision process over a pipe or socket.

## Ideas

### Building on the fire clock
1. **Wave to stoke the fire:** frame differencing finds motion, and flames flare up wherever you move. Wave and it roars, stay still and it dies to embers. A fast swipe sets off an explosion. Easy, since it reuses `fire.cc`.
2. **Colour-sampling fire:** show an object to the camera and the fire takes its colour. Point it at a banana and the fire turns yellow. Easy: read the average hue in the centre of the image, then build a palette from it.

### Funny
3. **Eyes that follow you** ⭐: two big cartoon eyes track your face around the room. They blink now and then, squint when you come too close, look around bored when nobody is there, and act surprised when someone shows up. Medium: face detection plus a little personality logic.
4. **Face to emoji:** spots a smile, surprise or an open mouth and shows a matching pixel-art face, or makes faces back at you. Medium to hard: needs face landmarks (MediaPipe).

### Mirrors and photos
5. **Pixel mirror with filters:** a live 64×32 mirror with switchable filters: fake thermal camera, neon edges, 8-bit game palette, or a green-rain look from your outline. Easy to medium.
6. **Pixel-art photo booth:** a 3-2-1 countdown on the panel, a flash, then your portrait as 64×32 pixel art. The full photo is saved on the Pi. Easy to medium.

### Game
7. **Body-controlled game:** your left/right position in front of the camera steers a paddle or a small ship. An original little game with the panel as the screen. Medium.

## Shortlist
- **#3, eyes that follow you:** the most laughs for the effort.
- **#1, wave to stoke the fire:** builds straight on what already runs.
