import { defineConfig } from 'vitest/config'
import { loadEnv } from 'vite'
import react from '@vitejs/plugin-react'
import istanbul from 'vite-plugin-istanbul'

// https://vite.dev/config/
export default defineConfig(({ mode }) => {
  const env = loadEnv(mode, process.cwd(), '')
  // 说明：
  // - Windows 本地服务（HttpFacesServer）会把仓库的 src/service/app/webroot 当作静态目录托管；
  // - 因此这里将构建产物直接输出到该目录，避免“再拷贝一份”导致版本错乱。
  // - base 使用 ./ 以兼容“非根路径/文件协议/被嵌入子目录”等场景（相对路径更稳）。
  const devProxyTarget = env.VITE_DEV_PROXY_TARGET || 'http://127.0.0.1:8080'

  return {
    base: './',
    plugins: [
      react(),
      process.env.CYPRESS_COVERAGE === '1'
        ? istanbul({
            include: ['src/**/*.ts', 'src/**/*.tsx'],
            exclude: ['**/*.d.ts'],
            extension: ['.ts', '.tsx'],
            cypress: true,
            requireEnv: false,
          })
        : undefined,
    ].filter(Boolean),
    server: {
      // 开发态通常是 Vite:5173 + 后端:8080 分离。
      // 通过代理避免 CORS（也更贴近生产同源：/api/v1/*）。
      proxy: {
        '/api': {
          target: devProxyTarget,
          changeOrigin: true,
        },
      },
    },
    build: {
      outDir: '../src/service/app/webroot',
      emptyOutDir: true,
      // Vite 8 / Rolldown：按函数形式拆第三方依赖。
      // ⚠️ 只拆 react 三件套：计划原文还要求把 antd/rc-* 归入单一 'vendor-antd'，但实测（Vite 8 /
      //   Rolldown）如此分组会把「仅懒加载页面使用」的 antd 组件经共享 vendor chunk **提升为入口
      //   eager 加载**（eager 1068 KB / 按组件再分 943 KB，均超 700 KB 预算）；不分组时默认分块为
      //   609.8 KB PASS。预算检查是硬门禁，故 antd 保持默认分块（按使用方就近归属）。
      rolldownOptions: {
        output: {
          manualChunks(id: string) {
            if (id.includes('node_modules/react/')
                || id.includes('node_modules/react-dom/')
                || id.includes('node_modules/react-router/')
                || id.includes('node_modules/react-router-dom/')) {
              return 'vendor-react'
            }
            return undefined
          },
        },
      },
    },
    test: {
      // 单测以 JUnit 格式落盘到 web/tests/reports/（已 gitignore），CI 据此上传 web-vitest-junit 工件，
      // 保证单测结果可判别、失败可回放；default 保留控制台可读输出。
      reporters: ['default', 'junit'],
      outputFile: { junit: 'tests/reports/junit.xml' },
    },
  }
})
