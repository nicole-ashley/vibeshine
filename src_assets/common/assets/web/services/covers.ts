import { apiPost } from '@/api/client';
import type { CoverCandidate } from '@/components/app-edit/AppEditCoverModal.types';

const GAME_DATABASE_URL = 'https://raw.githubusercontent.com/LizardByte/GameDB/gh-pages';

interface GameDatabaseBucketEntry {
  name?: unknown;
}

interface GameDatabaseImage {
  url?: unknown;
}

interface GameDatabaseRecord {
  id?: unknown;
  name?: unknown;
  cover?: GameDatabaseImage;
  artworks?: GameDatabaseImage[];
  screenshots?: GameDatabaseImage[];
}

interface CoverUploadResponse extends Record<string, unknown> {
  path?: unknown;
}

interface PlayniteCoverResponse extends Record<string, unknown> {
  status?: unknown;
}

function searchBucket(name: string): string {
  const prefix = name
    .substring(0, Math.min(name.length, 2))
    .toLocaleLowerCase()
    .replace(/[^a-z\d]/g, '');
  return prefix || '@';
}

function imageSlug(image: GameDatabaseImage | undefined): string {
  const url = typeof image?.url === 'string' ? image.url : '';
  return /\/([^/.]+)\.[^/.]+$/.exec(url)?.[1] ?? '';
}

function gameIdentity(game: GameDatabaseRecord): { id: string; name: string } {
  return {
    id: typeof game.id === 'number' || typeof game.id === 'string' ? String(game.id) : '',
    name: typeof game.name === 'string' ? game.name : '',
  };
}

function coverCandidate(game: GameDatabaseRecord): CoverCandidate | null {
  const { id, name } = gameIdentity(game);
  const slug = imageSlug(game.cover);
  if (!id || !name || !slug) return null;
  return {
    name,
    key: `igdb_${id}`,
    url: `https://images.igdb.com/igdb/image/upload/t_cover_big/${slug}.jpg`,
    saveUrl: `https://images.igdb.com/igdb/image/upload/t_cover_big_2x/${slug}.png`,
  };
}

// Cropped to 16:9, as the launch splash fills the screen.
function wideThumbnail(slug: string): string {
  return `https://images.igdb.com/igdb/image/upload/t_screenshot_med/${slug}.jpg`;
}

/** Key art first, then screenshots. */
function splashCandidates(game: GameDatabaseRecord): CoverCandidate[] {
  const { id, name } = gameIdentity(game);
  if (!id || !name) return [];
  const slugs = [...(game.artworks ?? []), ...(game.screenshots ?? [])].map(imageSlug);
  return [...new Set(slugs)].filter(Boolean).map((slug) => ({
    name,
    key: `igdb_${id}_${slug}`,
    url: wideThumbnail(slug),
    saveUrl: `https://images.igdb.com/igdb/image/upload/t_1080p_2x/${slug}.jpg`,
  }));
}

/** The preview of an image that was chosen in the picker, or an empty string for any other file. */
export function splashPreviewUrl(path: string): string {
  const slug = /(?:^|[\\/])igdb_\d+_([a-z\d]+)\.png$/i.exec(path.trim())?.[1];
  return slug ? wideThumbnail(slug) : '';
}

async function searchGames(name: string): Promise<GameDatabaseRecord[]> {
  const trimmedName = name.trim();
  if (!trimmedName) return [];

  const response = await fetch(`${GAME_DATABASE_URL}/buckets/${searchBucket(trimmedName)}.json`);
  if (!response.ok) throw new Error('cover-search-failed');

  const bucket = (await response.json()) as Record<string, GameDatabaseBucketEntry>;
  const normalizedSearch = trimmedName.replace(/\s+/g, '.').toLocaleLowerCase();
  const matchingIds = Object.entries(bucket ?? {})
    .filter(([, item]) =>
      typeof item?.name === 'string'
        ? item.name.replace(/\s+/g, '.').toLocaleLowerCase().startsWith(normalizedSearch)
        : false,
    )
    .map(([id]) => id);

  const games = await Promise.all(
    matchingIds.map(async (id): Promise<GameDatabaseRecord | null> => {
      try {
        const gameResponse = await fetch(
          `${GAME_DATABASE_URL}/games/${encodeURIComponent(id)}.json`,
        );
        return gameResponse.ok ? ((await gameResponse.json()) as GameDatabaseRecord) : null;
      } catch {
        return null;
      }
    }),
  );

  return games.filter((game): game is GameDatabaseRecord => game !== null);
}

export async function searchCovers(name: string): Promise<CoverCandidate[]> {
  return (await searchGames(name))
    .map(coverCandidate)
    .filter((candidate): candidate is CoverCandidate => candidate !== null);
}

export async function searchSplashImages(name: string): Promise<CoverCandidate[]> {
  return (await searchGames(name)).flatMap(splashCandidates);
}

export async function uploadCover(cover: CoverCandidate): Promise<string> {
  const response = await apiPost<CoverUploadResponse>('/api/covers/upload', {
    key: cover.key,
    url: cover.saveUrl,
  });
  if (typeof response.path !== 'string' || !response.path) throw new Error('cover-upload-failed');
  return response.path;
}

export async function updatePlayniteCover(
  playniteId: string,
  cover: CoverCandidate,
): Promise<void> {
  const response = await apiPost<PlayniteCoverResponse>('/api/playnite/cover', {
    playnite_id: playniteId,
    cover_key: cover.key,
  });
  if (response.status !== true) throw new Error('playnite-cover-update-failed');
}
