<script setup>
defineProps({ variant: { type: String, default: 'hero' } })
const artwork = import.meta.env.BASE_URL + 'illustrations/anime-companions.png'
</script>

<template>
  <div class="anime-companions" :class="`anime-companions--${variant}`" aria-hidden="true">
    <span class="companion-orbit orbit-one"></span><span class="companion-orbit orbit-two"></span>
    <span class="companion-star star-one">✦</span><span class="companion-star star-two">✧</span><span class="companion-star star-three">✦</span>
    <img :src="artwork" alt="" width="1312" height="1199" decoding="async" :fetchpriority="variant === 'welcome' || variant === 'hero' ? 'high' : 'auto'" />
    <span v-if="variant === 'hero' || variant === 'welcome'" class="companion-sticker"><span>✧</span> YOUR TECH GIRLS</span>
  </div>
</template>
