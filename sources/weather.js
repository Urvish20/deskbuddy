const { send } = require('../device');

const CODES = {
  0: 'Clear', 1: 'Mostly clear', 2: 'Partly cloudy', 3: 'Cloudy', 45: 'Fog', 48: 'Fog',
  51: 'Drizzle', 53: 'Drizzle', 55: 'Drizzle', 61: 'Rain', 63: 'Rain', 65: 'Heavy rain',
  80: 'Showers', 81: 'Showers', 82: 'Heavy rain', 95: 'Thunder', 96: 'Thunder', 99: 'Thunder',
};

async function update() {
  try {
    const lat = process.env.WEATHER_LAT || '23.0225';
    const lon = process.env.WEATHER_LON || '72.5714';
    const url = `https://api.open-meteo.com/v1/forecast?latitude=${lat}&longitude=${lon}&current=temperature_2m,weather_code`;
    const r = await fetch(url, { signal: AbortSignal.timeout(10000) });
    const c = (await r.json()).current;
    // Retained, so the desk shows it right after it connects.
    send('weather', `${Math.round(c.temperature_2m)}|${CODES[c.weather_code] || 'Weather'}`, true);
  } catch (e) { console.error('weather:', e.message); }
}

function start() {
  update();
  setInterval(update, 30 * 60 * 1000);
}

module.exports = { start };
