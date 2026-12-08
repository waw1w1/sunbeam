<template>
    <section class="card mt-4" aria-labelledby="sunbeam-about">
        <div class="card-body">
            <h2 id="sunbeam-about">{{ chinese ? '关于 Sunbeam' : 'About Sunbeam' }}</h2>
            <p v-if="chinese">
                Sunbeam 是从 <a :href="upstream">Sunshine</a> 派生并独立维护的开源项目。
                本项目遵循 Sunshine 的 <a href="/assets/LICENSE.txt">GNU GPL 第 3 版</a>许可条款，
                保留上游版权声明和<a href="/assets/NOTICE.txt">第三方声明</a>。
            </p>
            <p v-else>
                Sunbeam is an independently maintained fork of <a :href="upstream">Sunshine</a>.
                It follows the same <a href="/assets/LICENSE.txt">GNU GPL version 3</a> terms and retains
                upstream copyright and <a href="/assets/NOTICE.txt">third-party notices</a>.
            </p>
            <h3 class="h5 mt-4">{{ chinese ? '内置 ddns-go' : 'Built-in ddns-go' }}</h3>
            <p v-if="chinese">
                在 <a href="/config#ddns">配置 → DDNS Go</a> 中开启动态域名解析。
                家里的公网 IP 变化后，仍可用同一个域名连接。感谢 jeessy 和
                <a :href="ddns">ddns-go</a> 项目贡献者。
            </p>
            <p v-else>
                Enable dynamic DNS in <a href="/config#ddns">Configuration → DDNS Go</a>
                to keep connecting with the same hostname when your home IP changes.
                Thanks to jeessy and the <a :href="ddns">ddns-go</a> contributors.
            </p>
            <p class="mb-0 small">Copyright (c) 2020 jeessy · <a href="/assets/NOTICE.txt">{{ chinese ? 'MIT 许可证' : 'MIT License' }}</a></p>
            <h3 class="h5 mt-4">{{ chinese ? '虚拟 HID 键盘与鼠标' : 'Virtual HID keyboard and mouse' }}</h3>
            <p v-if="chinese">
                Windows 版通过 <a :href="vhf">Nonary/libvirtualgamepad v0.1.0-beta.10</a>
                接入虚拟键鼠。含键鼠驱动的安装包使用来自 Vibeshine 2.18.9 的签名 VHF 驱动。
            </p>
            <p v-else>
                On Windows, Sunbeam uses <a :href="vhf">Nonary/libvirtualgamepad v0.1.0-beta.10</a>
                for virtual keyboard and mouse input. Bundles with HID support include the signed
                VHF driver from Vibeshine 2.18.9.
            </p>
            <p class="mb-0 small">Copyright (c) 2026 Chase Payne · <a href="/assets/ThirdParty-VHF.txt">MIT License</a></p>
        </div>
    </section>
    <div class="card mt-4">
        <div class="card-body">
            <h2>{{ $t('resource_card.resources') }}</h2>
            <div class="d-flex flex-wrap gap-2 mt-4">
                <a class="btn btn-primary" href="https://github.com/waw1w1/sunbeam" target="_blank">
                  <SimpleIcon icon="GitHub" :size="18" class="icon"></SimpleIcon>
                  Sunbeam
                </a>
                <a class="btn btn-success" href="https://app.lizardbyte.dev" target="_blank">
                  <Globe :size="18" class="icon"></Globe>
                  {{ $t('resource_card.lizardbyte_website') }}
                </a>
                <a class="btn btn-info" href="https://docs.lizardbyte.dev/projects/sunshine/latest/" target="_blank">
                  <BookOpen :size="18" class="icon"></BookOpen>
                  Sunshine · {{ $t('resource_card.documentation') }}
                </a>
                <a class="btn btn-primary" href="https://app.lizardbyte.dev/discord" target="_blank">
                  <SimpleIcon icon="Discord" :size="18" class="icon"></SimpleIcon>
                  LizardByte Discord
                </a>
                <a class="btn btn-secondary" href="https://github.com/orgs/LizardByte/discussions" target="_blank">
                  <SimpleIcon icon="GitHub" :size="18" class="icon"></SimpleIcon>
                  LizardByte · {{ $t('resource_card.github_discussions') }}
                </a>
            </div>
        </div>
    </div>
</template>

<script setup>
import { computed } from 'vue'
import { useI18n } from 'vue-i18n'
import { BookOpen, Globe } from '@lucide/vue'
import SimpleIcon from './SimpleIcon.vue'

const { locale } = useI18n()
const chinese = computed(() => locale.value.startsWith('zh'))
const upstream = 'https://github.com/SunshineStream/Sunshine'
const ddns = 'https://github.com/jeessy2/ddns-go'
const vhf = 'https://github.com/Nonary/libvirtualgamepad/tree/5a3e4d222dd0b87556d4c564eb58b450ab579fb0'
</script>
