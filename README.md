# DeskBuddy server

Node + Express + SQLite backend and a plain HTML dashboard for the ESP32 desk assistant.

```
Browser dashboard  <-->  this server  <-->  ESP32 desk (HTTPS, no broker needed)
                           ^   ^   ^
          Gmail (IMAP) ----+   |   +---- GitHub webhook, generic webhook
                               +---- website uptime checks, weather, reminders
```

The desk opens an outgoing HTTPS connection to this server and waits for commands, so it works behind any home router. There is no MQTT broker and nothing to pay for. The desk proves who it is with a secret key (`DEVICE_KEY`).

## What it does

- Login with roles: admin (everything), member (send and control), viewer (read only)
- Notification history saved in SQLite, shown live in the dashboard
- Gmail alerts, GitHub alerts (push, issues, PRs, comments, failed builds), website down and up alerts
- Generic webhook so Zapier, n8n or any script can post to your desk
- Reminders: daily, weekdays, or one time (India time by default)
- Focus timer with daily stats for the last 7 days
- Weather screen and 10 animated faces (plus an auto cycle that changes face every 6 seconds)
- Animated text: typewriter, scrolling banner, wave, one word at a time
- Map navigation: search a place, get a route, and the desk shows the next turn as an arrow, distance and street name
- Draw on the desk: sketch on a 128x64 pad or import a photo, then show it on the OLED
- Stat screen: show one number (like "Leads today: 12"), updatable from other apps through the webhook
- Do Not Disturb: messages are saved to history but not shown, and the desk switches to the busy face (uptime alerts still come through)
- Touch gestures on the device: tap, double tap, long press

## 1. Run the server locally first

```
cd deskbuddy-server
npm install
cp .env.example .env     # then fill in the values
npm start
```

Open http://localhost:3000 and log in with `ADMIN_USER` and `ADMIN_PASS`.

## 2. Get a public URL

Quick test from your own PC: run the server, then `cloudflared tunnel --url http://localhost:3000` (install with `winget install Cloudflare.cloudflared`). It prints a free https URL. The URL changes every time you restart the tunnel, and your PC must stay on.

Permanent URL on Render:

1. Push this folder to a GitHub repo (the `.gitignore` keeps `.env` and the database out).
2. On render.com, create a Web Service from the repo. Build command `npm install`, start command `npm start`.
3. Add every variable from `.env.example` under Environment.
4. Set the health check path to `/healthz`.

### Important: free hosting limits

- Render's free web service sleeps after about 15 minutes without web traffic. While asleep, Gmail alerts, reminders and uptime checks stop. A free pinger such as UptimeRobot hitting `/healthz` every 5 minutes keeps it awake.
- Render's free disk is wiped on every deploy and restart, so SQLite history, reminders, monitors and users would be lost. To keep data, attach a persistent disk (paid) and set `DB_PATH=/data/deskbuddy.db`, or run the server somewhere with a real disk: an Oracle Cloud always-free VM, a Raspberry Pi, or an old PC at home.
- Users are re-created from `ADMIN_USER` and `ADMIN_PASS` on a fresh database, so you can always log in again, but anything you added in the dashboard would be gone.

## 3. Connect the sources

Gmail: turn on 2-step verification, create an app password at myaccount.google.com/apppasswords, make sure IMAP is enabled, then set `GMAIL_USER` and `GMAIL_APP_PASSWORD`. Gmail is disabled by default; set `GMAIL_ENABLED=true` to connect.

GitHub: in a repo, go to Settings, Webhooks, Add webhook. Payload URL `https://YOUR-APP.onrender.com/webhook/github`, content type `application/json`, secret = your `GITHUB_WEBHOOK_SECRET`. Choose the events you want (pushes, issues, pull requests, issue comments, workflow runs).

Website monitors: add URLs in the dashboard. Checked every 2 minutes. When a site goes down the desk shows the alert face and a message.

Anything else:

```
curl -X POST "https://YOUR-APP.onrender.com/webhook/generic?key=YOUR_WEBHOOK_KEY" \
  -H "Content-Type: application/json" -d '{"text":"New lead from website"}'
```

## 4. Flash the firmware

Open `firmware/deskbuddy.ino` in Arduino IDE. Set your WiFi, `SERVER_URL` (your public https URL, no trailing slash) and `DEVICE_KEY` (the same value as on the server). Install the U8g2 library. The dashboard shows "device online" once it connects.

Wiring: OLED SDA to GPIO5, SCL to GPIO6, touch OUT to GPIO4, touch and OLED on 3V3 and GND.

Touch gestures:

- Tap: next screen (clock, weather, face), or dismiss a message
- Double tap: show the inbox
- Long press: start or stop a 25 minute focus timer

## New in v3: how the big features work

Navigation: the dashboard (open on your phone) finds your position with the browser's GPS, asks a free OpenStreetMap routing server for a route, and sends only the next turn to the desk every few seconds. Search uses OpenStreetMap Nominatim, routing uses routing.openstreetmap.de. Both are free public services meant for light personal use. Notes:

- Browsers only give GPS to HTTPS pages, so use your deployed URL on the phone (localhost works on the same computer).
- Keep the page open with the screen on. Phones pause web pages in the background, which stops updates.
- Use Simulate to test the arrows indoors. It replays the route without GPS movement.
- Turn-by-turn quality is as good as OpenStreetMap data. Treat it as a glance aid and never look at the desk while driving. Use a proper navigation app for the actual drive.

Drawing: the pad sends a 1024 byte bitmap. Photos are converted to black and white with dithering. The picture stays on screen for 30 seconds, or until you tap.

Stat screen and webhook examples:

```
curl -X POST "https://YOUR-APP.onrender.com/webhook/generic?key=YOUR_WEBHOOK_KEY" \
  -H "Content-Type: application/json" -d '{"label":"Leads today","value":"12","show":true}'
```

Animated text and faces can also be driven by the API (`/api/anim`, `/api/face`) if you want to script them.

## Ideas for next

- A small piezo buzzer on a free GPIO for notification sounds
- Google Calendar: next meeting countdown
- Battery percentage using a voltage divider on an analog pin
- A second touch pad or a rotary encoder for menu control

## Security notes

- Set a long random `SESSION_SECRET` so logins survive restarts.
- The desk connection uses HTTPS but does not verify the server certificate (`setInsecure`). Fine for a desk toy. To verify it, load your host's root CA with `client.setCACert()`.
- Keep `DEVICE_KEY` long and random. Anyone with it can pretend to be the desk.
- Login attempts are limited, passwords are hashed with scrypt, and sessions are HttpOnly cookies.
- The server file `.env` holds your secrets. Never commit it.
