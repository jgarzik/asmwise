# Publishing `asmwise.io` on Cloudflare Pages

This repository uses **Cloudflare Pages Direct Upload via Wrangler** (driven by GitHub Actions on `main` and an optional local Python 3 deploy helper). That keeps the public open-source repo cleanly separated from your private Cloudflare account.

---

## Privacy & Security Model

To keep a heavily public open-source repo safe while protecting private Cloudflare account details:

| Information                             | Public in Repo? | Where It Lives                                                                            |
| --------------------------------------- | --------------- | ----------------------------------------------------------------------------------------- |
| Domain (`asmwise.io`) & GitHub repo URL | Yes             | `site/index.html`, `site/public/sitemap.xml`                                              |
| Cloudflare account email                | **Never**       | Not needed by Wrangler or GitHub Actions                                                  |
| `CLOUDFLARE_API_TOKEN`                  | **Never**       | GitHub `production` Environment Secret & gitignored `site/.env.local`                     |
| `CLOUDFLARE_ACCOUNT_ID`                 | **Never**       | GitHub `production` Environment Secret & gitignored `site/.env.local`                     |
| `CF_PAGES_PROJECT` (Pages project slug) | **Never**       | GitHub `production` Environment Secret (masked in CI logs) & gitignored `site/.env.local` |
| `CLOUDFLARE_ZONE_ID`                    | **Never**       | Not needed (custom domains are bound once in CF Dashboard)                                |

### Automated Enforcement

- `site/scripts/check_privacy.py` runs in `npm run lint`, `npm run check`, `site/scripts/deploy.py`, and GitHub Actions CI. It fails the build if an email address, 32-hex Cloudflare Account/Zone ID, API token, hardcoded `CF_PAGES_PROJECT`, tracked `.env`/`.dev.vars` file, or hardcoded `*.pages.dev` URL appears in committed website/workflow files.
- **No third-party beacons:** All fonts (`Space Grotesk`, `Inter`, `JetBrains Mono`) are self-hosted via `@fontsource-variable/*` with `assetsInlineLimit: 0`, and `site/public/_headers` enforces a strict `Content-Security-Policy: default-src 'self'; script-src 'self'; style-src 'self'; font-src 'self'`.
- **Fork PR safety:** `.github/workflows/site.yml` runs lint/build checks on PRs with `permissions: contents: read` and **zero secrets**. Deployment only runs on `push` to `main` (or manual `workflow_dispatch` on `main`) inside the protected `production` environment.

---

## One-Time Cloudflare Setup

1. **Create a Direct Upload Pages project**
   - In the Cloudflare Dashboard, open **Workers & Pages → Create → Pages → Direct Upload**.
   - Choose a project name (for example, `asmwise`) and create the project. (Do **not** connect the Cloudflare GitHub OAuth App; GitHub Actions pushes compiled `site/dist/` directly.)
2. **Attach your custom domain (`asmwise.io` & `www.asmwise.io`)**
   - Open your Pages project → **Custom domains → Set up a custom domain**.
   - Add `asmwise.io` and `www.asmwise.io`. Since the zone is active on Cloudflare, DNS records and TLS are provisioned automatically.
3. **Add a `www` → apex 301 Redirect Rule**
   - Cloudflare Pages `_redirects` only handles relative paths (not domain-level redirects).
   - Open your `asmwise.io` zone → **Rules → Redirect Rules → Create rule** (or pick the **"Redirect from WWW to root"** template):
     - **When incoming requests match:** Custom filter expression → `Hostname` `equals` `www.asmwise.io`
     - **Type:** Dynamic → `concat("https://asmwise.io", http.request.uri.path)`
     - **Status code:** `301` · check **Preserve query string**.
4. **Create a least-privilege API Token**
   - In Cloudflare Dashboard → **My Profile → API Tokens → Create Token → Custom Token (Get started)**.
   - **Permissions:** `Account` → `Cloudflare Pages` → `Edit` (nothing else).
   - **Account Resources:** `Include` → select **only** the specific account hosting the project.
   - **Never** use your Global API Key.

---

## One-Time GitHub Actions Setup

1. In your GitHub repo, open **Settings → Environments → New environment** and name it **`production`**.
2. Under **Deployment branches and tags**, restrict deployments to **`main`** only (and optionally enable **Required reviewers** if you want manual click-to-approve on every site deploy).
3. Add the following three **Environment Secrets** inside **`production`** (storing `CF_PAGES_PROJECT` as a secret ensures GitHub masks the project slug in public CI logs):
   - `CLOUDFLARE_API_TOKEN` — your scoped Pages-Edit API token.
   - `CLOUDFLARE_ACCOUNT_ID` — your 32-hex Cloudflare Account ID.
   - `CF_PAGES_PROJECT` — your Cloudflare Pages project name.

Once configured, any push to `main` touching `site/**` automatically runs the full lint/build/HTML/privacy pipeline and deploys `site/dist/` to `asmwise.io`.

---

## Local Development, Linting & Manual Deployment

```bash
cd site
npm ci

# Start Vite dev server
npm run dev

# Run the complete validation pipeline
npm run check
```

### Manual Local Deploy (`site/scripts/deploy.py`)

```bash
# 1. Create a local gitignored env file (NEVER commit it)
cp site/.env.example site/.env.local
# Edit site/.env.local with CLOUDFLARE_ACCOUNT_ID, CLOUDFLARE_API_TOKEN, CF_PAGES_PROJECT

# 2. Verify environment and privacy checks
python3 site/scripts/deploy.py --check-env

# 3. Run full check + build without uploading
python3 site/scripts/deploy.py --dry-run

# 4. Deploy a non-production preview branch
python3 site/scripts/deploy.py --preview staging

# 5. Deploy to production (branch: main; requires clean git tree or --allow-dirty)
python3 site/scripts/deploy.py --prod
```
