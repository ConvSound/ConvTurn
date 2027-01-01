// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
"use strict";

const byId = id => document.getElementById(id);
const audio = new AudioContext({ sampleRate: 44100 });
const embedded = JSON.parse(byId("audio").textContent);
const modes = [...document.querySelectorAll("#modes button")];
const controls = [...document.querySelectorAll(".transport button, #seek")];
const seek = byId("seek");
const cache = new Map();
let singer, selected = 0, buffers = [], tracks = [];
let duration = 0, position = 0, started = 0, origin = 0;
let looping = false, left = 0, right = 0;

async function decode(name) {
  const response = await fetch(embedded[name] || "../audio/" + name + ".wav");
  if (!response.ok) throw new Error(name);
  return audio.decodeAudioData(await response.arrayBuffer());
}

function waveform() {
  if (!buffers.length) return;
  const canvas = byId("wave");
  const width = canvas.width = Math.round(canvas.clientWidth * devicePixelRatio);
  const height = canvas.height = Math.round(canvas.clientHeight * devicePixelRatio);
  const ctx = canvas.getContext("2d");
  const samples = buffers[selected].getChannelData(0);
  const stride = samples.length / width;
  ctx.fillStyle = "#373936";
  for (let t = 0; t < duration; t++) ctx.fillRect(width * t / duration, 0, 1, height);
  ctx.fillStyle = "#f6f6f2";
  // Common vertical scale for every version of a take.
  const scale = height * (singer === "male" ? 2.2 : 1.32);
  for (let x = 0; x < width; x++) {
    let low = 0, high = 0;
    for (let i = Math.floor(x * stride); i < (x + 1) * stride && i < samples.length; i++) {
      low = Math.min(low, samples[i]);
      high = Math.max(high, samples[i]);
    }
    ctx.fillRect(x, height / 2 - high * scale, 1, 1 + (high - low) * scale);
  }
}

function show() {
  byId("time").textContent = position.toFixed(2);
  byId("duration").textContent = "/ " + duration.toFixed(2) + " s";
  byId("cursor").style.left = (100 * position / duration || 0) + "%";
  seek.value = position;
  const st = 2 * Math.sin(2 * Math.PI * position / duration);
  const last = singer === "female" ? "C major" : (st >= 0 ? "+" : "") + st.toFixed(2) + " st";
  byId("setting").textContent = ["Original", "+1.00 st", "Chromatic", last][selected];
}

function stop() {
  for (const { source, gain } of tracks) {
    source.stop();
    source.disconnect();
    gain.disconnect();
  }
  tracks = [];
  byId("play").textContent = "Play";
}

function start() {
  stop();
  if (!buffers.length) return;
  if (position >= duration || (looping && (position < left || position >= right))) {
    position = looping ? left : 0;
  }
  origin = position;
  started = audio.currentTime + 0.012;
  // Schedule all four sources on one clock. A comparison changes only the gains.
  tracks = buffers.map((buffer, i) => {
    const source = audio.createBufferSource();
    const gain = audio.createGain();
    source.buffer = buffer;
    source.loopStart = left;
    source.loopEnd = right;
    source.loop = looping;
    gain.gain.value = i === selected ? 1 : 0;
    source.connect(gain).connect(audio.destination);
    source.start(started, origin);
    return { source, gain };
  });
  byId("play").textContent = "Pause";
}

function tick() {
  if (tracks.length) {
    position = origin + Math.max(0, audio.currentTime - started);
    if (looping && position >= right) position = left + (position - left) % (right - left);
    if (position >= duration) {
      position = duration;
      stop();
    }
    show();
  }
  requestAnimationFrame(tick);
}

function setLoop(on) {
  looping = on;
  byId("loop").setAttribute("aria-pressed", on);
  const band = byId("loop-band");
  band.style.display = on ? "block" : "none";
  band.style.left = 100 * left / duration + "%";
  band.style.width = 100 * (right - left) / duration + "%";
  byId("in").textContent = left === 0 ? "Set in" : "In " + left.toFixed(2);
  byId("out").textContent = right === duration ? "Set out" : "Out " + right.toFixed(2);
  if (tracks.length) start();
}

function jump(seconds) {
  position = Math.min(duration, Math.max(0, seconds));
  if (looping && (position < left || position >= right)) setLoop(false);
  else if (tracks.length) start();
  show();
}

function choose(index) {
  selected = index;
  modes.forEach((button, i) => button.setAttribute("aria-pressed", i === index));
  tracks.forEach(({ gain }, i) => {
    gain.gain.setTargetAtTime(i === index ? 1 : 0, audio.currentTime, 0.004);
  });
  waveform();
  show();
}

async function load(voice) {
  if (voice === singer && buffers.length) return;
  stop();
  singer = voice;
  buffers = [];
  controls.forEach(control => control.disabled = true);
  const male = voice === "male";
  byId("male").setAttribute("aria-pressed", male);
  byId("female").setAttribute("aria-pressed", !male);
  byId("singer").textContent = male ? "M3 / Tenor" : "F2 / Soprano";
  byId("extra").textContent = male ? "Pitch curve" : "C major";
  byId("detail").textContent = male ? "−2 to +2 semitones" : "Singing · 70% · 40 ms";
  byId("status").textContent = "Loading recordings…";
  try {
    if (!cache.has(voice)) {
      const names = ["", "-plus1", "-auto", male ? "-curve" : "-major"];
      cache.set(voice, Promise.all(names.map(suffix => decode(voice + suffix))));
    }
    const decoded = await cache.get(voice);
    if (singer !== voice) return;
    buffers = decoded;
    position = left = 0;
    duration = right = buffers[0].duration;
    seek.max = duration;
    setLoop(false);
    choose(selected);
    controls.forEach(control => control.disabled = false);
    byId("status").textContent = "Space to play or pause. Use 1–4 to switch takes in sync. Drag the waveform to seek.";
  } catch (error) {
    cache.delete(voice);
    if (singer === voice) {
      byId("status").textContent = Object.keys(embedded).length
        ? "Audio could not be loaded. Download ConvTurn-Listening-Room.html again and open it in your browser."
        : "Audio could not be loaded. From the project root, run python examples/listen.py player.html and open player.html.";
    }
  }
}

byId("male").onclick = () => load("male");
byId("female").onclick = () => load("female");
modes.forEach((button, i) => button.onclick = () => choose(i));
byId("play").onclick = () => {
  audio.resume();
  if (tracks.length) stop();
  else start();
};
byId("start").onclick = () => jump(looping ? left : 0);
seek.oninput = () => jump(Number(seek.value));
byId("in").onclick = () => {
  left = Math.min(position, duration - 0.1);
  if (right - left < 0.1) right = duration;
  setLoop(true);
};
byId("out").onclick = () => {
  right = Math.max(position, 0.1);
  if (right - left < 0.1) left = 0;
  setLoop(true);
};
byId("loop").onclick = () => setLoop(!looping);
window.addEventListener("keydown", event => {
  if (event.ctrlKey || event.metaKey || event.altKey || !buffers.length) return;
  if (event.code === "Space") {
    event.preventDefault();
    if (!event.repeat) byId("play").click();
  } else if (/^[1-4]$/.test(event.key)) choose(Number(event.key) - 1);
  else if (event.key === "Escape") {
    left = 0;
    right = duration;
    setLoop(false);
  }
});
window.addEventListener("resize", waveform);
load("male");
tick();
