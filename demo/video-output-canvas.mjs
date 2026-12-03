export function videoOutputSize(video) {
  const scale = Math.min(1,
    video.clientWidth * devicePixelRatio / video.videoWidth,
    video.clientHeight * devicePixelRatio / video.videoHeight);
  return [
    Math.max(1, Math.round(video.videoWidth * scale)),
    Math.max(1, Math.round(video.videoHeight * scale)),
  ];
}

export function createBrowserSdrComparison({video, canvas, onFirstFrame, onError}) {
  const listeners = new Set();
  let enabled = false;
  let context;
  let request = null;

  function present(mediaTime = video.currentTime) {
    if (!enabled || video.seeking || video.readyState < 2) return;
    const [width, height] = videoOutputSize(video);
    if (canvas.width !== width || canvas.height !== height) {
      canvas.width = width;
      canvas.height = height;
    }
    context.drawImage(video, 0, 0, width, height);
    const first = canvas.hidden;
    canvas.hidden = false;
    if (first) onFirstFrame();
    for (const listener of listeners) listener({source: canvas, mediaTime});
  }

  function schedule() {
    if (!enabled || request !== null || video.ended) return;
    request = video.requestVideoFrameCallback((_now, {mediaTime}) => {
      request = null;
      present(mediaTime);
      schedule();
    });
  }

  video.addEventListener('loadeddata', () => present());
  video.addEventListener('seeked', () => present());
  video.addEventListener('play', schedule);
  return {
    get activeCanvas() { return canvas.hidden ? null : canvas; },
    onRenderedFrame(listener) {
      listeners.add(listener);
      return () => listeners.delete(listener);
    },
    setEnabled(next) {
      if (enabled === next) return;
      if (!next) {
        enabled = false;
        if (request !== null) video.cancelVideoFrameCallback(request);
        request = null;
        canvas.hidden = true;
        return;
      }
      context ??= canvas.getContext('2d', {alpha: false, colorSpace: 'srgb'});
      if (!context || !video.requestVideoFrameCallback) {
        onError(new Error('SDR canvas or video frame callbacks are unavailable'));
        return;
      }
      enabled = true;
      present();
      schedule();
    },
  };
}
