<script setup>
defineProps({ name: { type: String, required: true }, size: { type: Number, default: 22 } })

const paths = {
  sparkles: 'm12 3 2.5 6.5L21 12l-6.5 2.5L12 21l-2.5-6.5L3 12l6.5-2.5L12 3ZM20 2v4m-2-2h4M3 18v4m-2-2h4',
  heart: 'M20.8 4.6a5.5 5.5 0 0 0-7.8 0L12 5.7l-1.1-1.1a5.5 5.5 0 0 0-7.8 7.8L12 21l8.8-8.6a5.5 5.5 0 0 0 0-7.8Z',
  planet: 'M5 7a8 8 0 1 1 12 10A8 8 0 0 1 5 7ZM4 10C-2 17 4 23 15 15S26 1 19 4M7 5l1 1m8 12 1 1',

  thermometer: 'M10 14.5V5a2 2 0 0 1 4 0v9.5a4 4 0 1 1-4 0ZM12 8v10m5-11h3m-3 4h2',
  droplet: 'M12 3S5 10.3 5 15a7 7 0 0 0 14 0c0-4.7-7-12-7-12ZM9 15a3 3 0 0 0 3 3',
  bolt: 'M13 2 4 14h7l-1 8 10-13h-7l1-7Z',
  battery: 'M3 7h16v10H3zM21 10v4M7 10v4m4-4v4m4-4v4',
  bulb: 'M9 18h6m-5 3h4M8 14a6 6 0 1 1 8 0l-1 2H9l-1-2ZM12 1v1M3 4l1 1m16 0 1-1M1 10h2m18 0h2',
  gauge: 'M4.2 18a9 9 0 1 1 15.6 0H4.2ZM12 7V5M6 9l-1-1m13 1 1-1M12 15l4-5M10 15a2 2 0 1 0 4 0 2 2 0 0 0-4 0Z',
  motion: 'M12 12h.01M12 8a4 4 0 1 0 4 4M12 4a8 8 0 1 0 8 8M12 1v11l8-8',
  door: 'M4 21h16M6 21V3h12v18M9 21V5l6-2v18M12 12h.01',
  camera: 'M3 7h5l2-3h4l2 3h5v13H3zM12 10a4 4 0 1 0 0 8 4 4 0 0 0 0-8',
  settings: 'M12 8a4 4 0 1 0 0 8 4 4 0 0 0 0-8ZM10 3h4l1 3 3 1 3 3v4l-3 1-1 3-3 3h-4l-1-3-3-1-3-3v-4l3-1 1-3Z',
  rules: 'M5 4v16M5 8h8M5 16h8M13 5h7v6h-7zM13 13h7v6h-7z',
  edit: 'm15 4 5 5M4 20l5-1L21 7l-5-5L4 14v6Z',
  trash: 'M4 7h16M9 7V3h6v4M6 7l1 14h10l1-14M10 11v6M14 11v6',
  copy: 'M8 8h13v13H8zM16 8V3H3v13h5',
  activity: 'M3 12h4l3-7 4 14 3-7h4',
  bell: 'M18 8a6 6 0 0 0-12 0c0 7-3 7-3 9h18c0-2-3-2-3-9M10 21h4',
  chevron: 'm9 6 6 6-6 6',
  close: 'm6 6 12 12M18 6 6 18',
  grid: 'M4 4h6v6H4zM14 4h6v6h-6zM4 14h6v6H4zM14 14h6v6h-6z',
  devices: 'M4 5h16v12H4zM8 21h8M12 17v4M8 10h2l1-2 2 5 1-2h2',
  chip: 'M7 7h10v10H7zM10 10h4v4h-4zM9 3v4m6-4v4M9 17v4m6-4v4M3 9h4m-4 6h4m10-6h4m-4 6h4',
  plus: 'M12 5v14M5 12h14',
  search: 'M10.5 17a6.5 6.5 0 1 1 0-13 6.5 6.5 0 0 1 0 13Zm5-1.5 4.5 4.5',
  refresh: 'M20 7v5h-5M4 17v-5h5M6 8a7 7 0 0 1 12-2l2 3M4 15l2 3a7 7 0 0 0 12-2',
  logout: 'M10 17l5-5-5-5m5 5H3m5-7V4h12v16H8v-1',
  clock: 'M12 22a10 10 0 1 0 0-20 10 10 0 0 0 0 20Zm0-15v5l3 2',
  menu: 'M4 6h16M4 12h16M4 18h16',
  back: 'm11 5-7 7 7 7M4 12h16',
  check: 'm5 12 4 4L19 6',
  info: 'M12 22a10 10 0 1 0 0-20 10 10 0 0 0 0 20Zm0-11v6m0-10v.01',
  mail: 'M3 5h18v14H3zM3 7l9 6 9-6',
  lock: 'M6 10h12v11H6zM9 10V7a3 3 0 1 1 6 0v3',
  eye: 'M2 12s4-6 10-6 10 6 10 6-4 6-10 6S2 12 2 12Zm10 2a2 2 0 1 0 0-4 2 2 0 0 0 0 4Z',
}
</script>

<template>
  <svg :width="size" :height="size" viewBox="0 0 24 24" fill="none" stroke="currentColor"
    stroke-width="1.75" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true">
    <path :d="paths[name]" />
  </svg>
</template>
