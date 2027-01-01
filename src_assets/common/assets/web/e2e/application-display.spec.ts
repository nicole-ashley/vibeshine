import { test, expect, type Page } from '@playwright/test';

const uuid = '11111111-1111-4111-8111-111111111111';
const name = 'Display regression game';
type Interface = 'classic' | 'v2';
const layoutHint = 'This virtual display layout applies even when display automation is off.';

async function setup(page: Page, app: Record<string, unknown>, host: Record<string, unknown> = {}) {
  const config = {
    virtual_display_mode: 'disabled',
    virtual_display_layout: 'extended_primary_isolated',
    dd_configuration_option: 'verify_only',
    output_name: '',
    capture: 'wgc',
    ...host,
  };
  let apps = [{ uuid, name, cmd: 'C:\\Games\\game.exe', ...app }];
  const saves: Record<string, unknown>[] = [];
  await page.route('**/api/**', async (route) => {
    const path = new URL(route.request().url()).pathname;
    if (!path.startsWith('/api/')) {
      await route.continue();
      return;
    }
    let body: unknown = { status: true };
    if (path === '/api/auth/status') {
      body = { authenticated: true, login_required: false, credentials_configured: true };
    } else if (path === '/api/csrf-token') {
      body = { csrf_token: 'test-token' };
    } else if (path === '/api/configLocale') {
      body = { locale: 'en' };
    } else if (path === '/api/metadata') {
      body = { platform: 'windows', windows_build_number: 26100, version: '2.0.2' };
    } else if (path === '/api/config') {
      body = config;
    } else if (path === '/api/apps' && route.request().method() === 'POST') {
      const saved = route.request().postDataJSON();
      saves.push(saved);
      apps = [saved];
    } else if (path === '/api/apps') {
      body = { apps };
    } else if (path === '/api/auth/sessions') {
      body = { sessions: [] };
    } else if (path === '/api/playnite/status' || path === '/api/steam/status') {
      body = { installed: false, enabled: false, active: false };
    } else if (path.endsWith('/games') || path === '/api/display-devices') {
      body = [];
    }
    await route.fulfill({ json: body });
  });
  await page.route('**/assets/changelog.json', (route) =>
    route.fulfill({ json: { releases: [] } }),
  );
  return { saves, config };
}

async function open(page: Page, ui: Interface) {
  if (ui === 'v2') {
    await page.goto(`/v2/library/${uuid}`);
    await expect(page.locator('#app-display-layout')).toBeVisible();
  } else {
    await page.goto('http://127.0.0.1:5174/applications');
    await page.getByRole('button', { name, exact: false }).click();
    await expect(page.getByText('Extended + Primary (Isolated)', { exact: true })).toBeVisible();
  }
}

async function save(page: Page, ui: Interface) {
  const button = page
    .getByRole('button', {
      name: ui === 'v2' ? 'Save application' : /Save$/,
      exact: true,
    })
    .last();
  // Save an unrelated edit as well: merely opening the editor must preserve display policy.
  if (ui === 'v2' && !(await button.isEnabled())) {
    await page.locator('#app-name').fill(`${name} saved`);
  }
  await button.click();
}

for (const ui of ['classic', 'v2'] as const) {
  for (const width of [1440, 393]) {
    test(`${ui} choosing a primary isolated layout preserves inherited automation at ${width}px`, async ({
      page,
    }) => {
      await page.setViewportSize({ width, height: 1000 });
      const { saves } = await setup(page, {
        'virtual-screen': true,
        'virtual-display-mode': 'per_client',
        'virtual-display-layout': 'extended',
      });
      await open(page, ui);
      if (ui === 'v2') {
        await page.locator('#app-display-layout').selectOption('extended_primary_isolated');
      } else {
        await page.getByText('Extended + Primary (Isolated)', { exact: true }).click();
      }
      await expect(page.getByText(layoutHint)).toBeVisible();
      await save(page, ui);
      await expect.poll(() => saves.length).toBe(1);
      expect(saves[0]).toMatchObject({
        'virtual-screen': true,
        'virtual-display-mode': 'per_client',
        'virtual-display-layout': 'extended_primary_isolated',
      });
      expect(saves[0]['dd-configuration-option']).toBeFalsy();
      await open(page, ui);
      await expect(page.getByText(layoutHint)).toBeVisible();
      if (ui === 'v2') {
        await expect(page.locator('#app-display-mode')).toHaveValue('per_client');
        await expect(page.locator('#app-display-layout')).toHaveValue('extended_primary_isolated');
      } else {
        await expect(
          page.getByRole('radio', { name: 'Extended + Primary (Isolated)', exact: true }),
        ).toBeChecked();
      }
      expect(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth)).toBe(
        true,
      );
    });
  }

  test(`${ui} applies the explicit layout without rewriting disabled automation`, async ({ page }) => {
    const { saves } = await setup(page, {
      'virtual-screen': true,
      'virtual-display-mode': 'per_client',
      'virtual-display-layout': 'extended_primary_isolated',
      'dd-configuration-option': 'disabled',
    });
    await open(page, ui);
    await expect(page.getByText(layoutHint)).toBeVisible();
    await expect(page.getByRole('button', { name: 'Apply this layout for this game' })).toHaveCount(0);
    if (ui === 'v2') {
      await page.locator('#app-display-layout').selectOption('exclusive');
    } else {
      await page.getByText('Exclusive', { exact: true }).click();
    }
    await save(page, ui);
    await expect.poll(() => saves.length).toBe(1);
    expect(saves[0]).toMatchObject({
      'virtual-display-layout': 'exclusive',
      'dd-configuration-option': 'disabled',
    });
    await open(page, ui);
    await expect(page.getByText(layoutHint)).toBeVisible();
  });

  test(`${ui} applies an app virtual layout even with app verify only`, async ({ page }) => {
    const { saves } = await setup(page, {
      'virtual-screen': true,
      'virtual-display-mode': 'per_client',
      'virtual-display-layout': 'extended_primary_isolated',
      'dd-configuration-option': 'verify_only',
    });
    await open(page, ui);
    await expect(page.getByText(layoutHint)).toBeVisible();
    await save(page, ui);
    await expect.poll(() => saves.length).toBe(1);
    expect(saves[0]['dd-configuration-option']).toBe('verify_only');
  });

  test(`${ui} explains a generic app verify-only override`, async ({ page }) => {
    await setup(page, {
      'virtual-screen': true,
      'virtual-display-mode': 'per_client',
      'virtual-display-layout': 'extended_primary_isolated',
      'config-overrides': { dd_configuration_option: 'verify_only' },
    }, { dd_configuration_option: 'ensure_active' });
    await open(page, ui);
    await expect(page.getByText(layoutHint)).toBeVisible();
  });

  test(`${ui} preserves explicit choices equal to host defaults when the host later changes`, async ({
    page,
  }) => {
    const { saves, config } = await setup(
      page,
      {
        'virtual-screen': true,
        'virtual-display-mode': 'per_client',
        'virtual-display-layout': 'extended_primary_isolated',
        'dd-configuration-option': 'ensure_active',
      },
      {
        virtual_display_mode: 'per_client',
        output_name: 'sunshine:virtual_display',
      },
    );
    await open(page, ui);
    await save(page, ui);
    await expect.poll(() => saves.length).toBe(1);
    expect(saves[0]).toMatchObject({
      'virtual-screen': true,
      'virtual-display-mode': 'per_client',
      'virtual-display-layout': 'extended_primary_isolated',
    });
    config.virtual_display_mode = 'disabled';
    config.virtual_display_layout = 'exclusive';
    config.output_name = '';
    await open(page, ui);
    if (ui === 'v2') {
      await expect(page.locator('#app-display-mode')).toHaveValue('per_client');
      await expect(page.locator('#app-display-layout')).toHaveValue('extended_primary_isolated');
    } else {
      await expect(
        page.getByRole('radio', { name: 'Extended + Primary (Isolated)', exact: true }),
      ).toBeChecked();
    }
  });
}

for (const ui of ['classic', 'v2'] as const) {
  test(`${ui} switching a physical game to per-client virtual display persists the selection`, async ({
    page,
  }) => {
    const { saves } = await setup(
      page,
      {
        'virtual-display-mode': 'disabled',
        'virtual-screen': false,
      },
      { dd_configuration_option: 'disabled' },
    );
    if (ui === 'v2') {
      await page.goto(`/v2/library/${uuid}`);
      await page.getByRole('radio', { name: 'Use Vibeshine virtual display', exact: true }).check();
      await page.locator('#app-display-mode').selectOption('per_client');
      await page.locator('#app-display-layout').selectOption('extended_primary_isolated');
    } else {
      await page.goto('http://127.0.0.1:5174/applications');
      await page.getByRole('button', { name, exact: false }).click();
      await page.getByText('Use Vibeshine virtual display', { exact: true }).click();
      await page.getByText('Virtual Display (Per Client) — Recommended', { exact: true }).click();
      await page.getByText('Extended + Primary (Isolated)', { exact: true }).click();
    }
    await expect(page.getByText(layoutHint)).toBeVisible();
    await save(page, ui);
    await expect.poll(() => saves.length).toBe(1);
    expect(saves[0]).toMatchObject({
      'virtual-screen': true,
      'virtual-display-mode': 'per_client',
      'virtual-display-layout': 'extended_primary_isolated',
    });
    expect(saves[0]['dd-configuration-option']).toBeFalsy();
    await open(page, ui);
  });
}

test('classic recognizes an explicit per-client mode even when it matches the host', async ({
  page,
}) => {
  const { saves } = await setup(
    page,
    {
      'virtual-display-mode': 'per_client',
      'virtual-display-layout': 'extended_primary_isolated',
    },
    { virtual_display_mode: 'per_client' },
  );
  await open(page, 'classic');
  await save(page, 'classic');
  await expect.poll(() => saves.length).toBe(1);
  expect(saves[0]).toMatchObject({ 'virtual-screen': true, 'virtual-display-mode': 'per_client' });
});

test('classic inherited display selection stays inherited on save', async ({ page }) => {
  const { saves } = await setup(
    page,
    {},
    {
      virtual_display_mode: 'per_client',
      output_name: 'sunshine:virtual_display',
    },
  );
  await page.goto('http://127.0.0.1:5174/applications');
  await page.getByRole('button', { name, exact: false }).click();
  await save(page, 'classic');
  await expect.poll(() => saves.length).toBe(1);
  expect(saves[0]).not.toHaveProperty('virtual-screen');
  expect(saves[0]).not.toHaveProperty('virtual-display-mode');
  expect(saves[0]).not.toHaveProperty('display-output');
});

for (const ui of ['classic', 'v2'] as const) {
  test(`${ui} launch splash choices survive save and reopen`, async ({ page }) => {
    const { saves } = await setup(
      page,
      {
        'launch-splash': 'plain',
        'virtual-screen': true,
        'virtual-display-mode': 'per_client',
      },
      { launch_splash_color: '#204060' },
    );
    await open(page, ui);
    // Starts from the host's color, without storing it until it is changed.
    const color =
      ui === 'v2' ? page.locator('#app-launch-splash-color') : page.getByLabel('Background color');
    await expect(color).toHaveValue('#204060');
    await page
      .getByText('Show the application as soon as any window opens', { exact: true })
      .first()
      .scrollIntoViewIfNeeded();
    await color.fill('#aabbcc');
    await page
      .getByLabel('Show the application as soon as any window opens')
      .check({ force: true });
    const hideName = page.getByLabel("Hide the application's name");
    await hideName.check({ force: true });
    await save(page, ui);
    await expect.poll(() => saves.length).toBe(1);
    expect(saves[0]).toMatchObject({
      'launch-splash': 'plain',
      'launch-splash-color': '#aabbcc',
      'launch-splash-any-window': true,
      'launch-splash-hide-name': true,
    });
    await open(page, ui);
    await expect(color).toHaveValue('#aabbcc');
    await expect(hideName).toBeChecked();
  });
}

test('v2 remote monitors have no launch splash', async ({ page }) => {
  await setup(page, { 'remote-monitor-profile': true });
  await page.goto(`/v2/library/${uuid}`);
  await expect(page.locator('#app-name')).toBeVisible();
  await expect(page.locator('#app-launch-splash')).toHaveCount(0);
});

test('v2 launch splash image comes from the game database', async ({ page }) => {
  const { saves } = await setup(page, { 'virtual-screen': true });
  const uploads: Record<string, unknown>[] = [];
  await page.route('**/api/covers/upload', async (route) => {
    const body = route.request().postDataJSON();
    uploads.push(body);
    await route.fulfill({
      json: { status: true, path: `C:/Vibeshine/config/covers/${body.key}.png` },
    });
  });
  await page.route('https://raw.githubusercontent.com/LizardByte/GameDB/**', (route) =>
    route.fulfill({
      json: route.request().url().includes('/buckets/')
        ? { 7: { name } }
        : {
            id: 7,
            name,
            cover: { url: '//images.igdb.com/igdb/image/upload/t_thumb/co1.jpg' },
            artworks: [{ url: '//images.igdb.com/igdb/image/upload/t_thumb/ar1.jpg' }],
            screenshots: [
              { url: '//images.igdb.com/igdb/image/upload/t_thumb/sc1.jpg' },
              { url: '//images.igdb.com/igdb/image/upload/t_thumb/ar1.jpg' },
            ],
          },
    }),
  );
  await page.route('https://images.igdb.com/**', (route) =>
    route.fulfill({
      contentType: 'image/svg+xml',
      body: '<svg xmlns="http://www.w3.org/2000/svg" width="16" height="9"/>',
    }),
  );
  await open(page, 'v2');
  await page.getByRole('button', { name: 'Find image' }).click();
  const options = page.getByRole('button', { name: `Use ${name} image` });
  await expect(options).toHaveCount(2);
  await options.first().click();
  await expect(page.locator('#app-launch-splash')).toHaveValue('image');
  await expect(page.getByAltText('The chosen launch splash image')).toBeVisible();
  await page.getByLabel("Hide the application's name").check({ force: true });
  expect(uploads).toEqual([
    {
      key: 'igdb_7_ar1',
      url: 'https://images.igdb.com/igdb/image/upload/t_1080p_2x/ar1.jpg',
    },
  ]);
  await save(page, 'v2');
  await expect.poll(() => saves.length).toBe(1);
  expect(saves[0]).toMatchObject({
    'launch-splash': 'image',
    'launch-splash-image': 'C:/Vibeshine/config/covers/igdb_7_ar1.png',
    'launch-splash-hide-name': true,
  });
  // The cover stays as it was.
  expect(saves[0]).not.toHaveProperty('image-path');
  await open(page, 'v2');
  await expect(page.getByAltText('The chosen launch splash image')).toBeVisible();
});
