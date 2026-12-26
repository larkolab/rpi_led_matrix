#!/bin/sh
# Downloads the hand models for snow-clock's camera gestures into ./models
# (MediaPipe models converted to ONNX, from the OpenCV model zoo, Apache 2.0).
set -e
cd "$(dirname "$0")"
mkdir -p models
base=https://huggingface.co/opencv
for m in palm_detection_mediapipe handpose_estimation_mediapipe; do
  f=${m}_2023feb.onnx
  [ -f "models/$f" ] || curl -fL -o "models/$f" "$base/$m/resolve/main/$f"
done
cd models
sha256sum -c <<SUMS
78ff51c38496b7fc8b8ebdb6cc8c1abb02fa6c38427c6848254cdaba57fcce7c  palm_detection_mediapipe_2023feb.onnx
db0898ae717b76b075d9bf563af315b29562e11f8df5027a1ef07b02bef6d81c  handpose_estimation_mediapipe_2023feb.onnx
SUMS
