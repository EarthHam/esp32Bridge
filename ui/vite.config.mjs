import { defineConfig } from 'vite';
import vue from '@vitejs/plugin-vue';
import { viteSingleFile } from 'vite-plugin-singlefile';

export default defineConfig({
	base: './',
	plugins: [vue(), viteSingleFile()],
	css: { postcss: { plugins: [] } },
	build: {
		target: 'es2020',
		assetsInlineLimit: 1000000,
		cssCodeSplit: false,
	},
	server: {
		proxy: {
			'/api': {
				target: process.env.DEVICE_URL || 'http://192.168.10.106:18080',
			},
		},
	},
});
