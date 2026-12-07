// Fonctions du firmware et leur version minimale (features.ts) : la comparaison de versions, ce que read() en
// tire pour un boitier, et ce qu'en fait le VRAI registre d'OpenCloudApp (liste des horaires montree ou non,
// envoi refuse). Et la garde contre une fonction declaree pour une version qui n'existe pas encore.
import { test, beforeEach } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { fileURLToPath } from "node:url";
import { dirname, join } from "node:path";
import { family } from "../src/index.js";
import { FEATURE, FEATURES, featuresOf, parseVersion, versionAtLeast } from "../src/features.js";
import { SCHED_LIST_ID, clearScheduleBoxes } from "../src/schedule-list.js";
import { registerDeviceFamily, clearDeviceFamilies, applyMessage, boxState, buildListWrite, familyById, missingFeature } from "../opencloudapp/server/src/device-families.js";

const ROOT = "openprofalux";
const BOX = "opf-2d5efba03f";
const here = dirname(fileURLToPath(import.meta.url));
/** La version du firmware de ce depot (PROJECT_VER de firmware/CMakeLists.txt, sans OPF_VERSION). */
function projectVersion(cmake: string): string {
  const m = /^set\(PROJECT_VER "([^"]+)"\)/m.exec(cmake);
  if (!m) throw new Error("PROJECT_VER introuvable dans firmware/CMakeLists.txt");
  return m[1]!;
}
const status = (fw: string): void => {
  applyMessage(`${ROOT}/${BOX}/system/status`, JSON.stringify({ fw, target: "m5-atom-lite" }), true, 1);
};

beforeEach(() => { clearDeviceFamilies(); clearScheduleBoxes(); });

test("version : X.Y.Z numerique, suffixe de build ignore, forme inconnue illisible", () => {
  assert.deepEqual(parseVersion("0.2.21"), [0, 2, 21]);
  assert.deepEqual(parseVersion("0.2.21-test171"), [0, 2, 21]);
  assert.deepEqual(parseVersion("0.2.16+cloud"), [0, 2, 16]);
  assert.deepEqual(parseVersion(" v1.0.3 "), [1, 0, 3]);
  for (const bad of ["", "0.2", "0.2.x", "abc", "0.2.21test", "1.2.3.4"]) assert.equal(parseVersion(bad), null, bad);
  // numerique, pas alphabetique : 0.2.10 vient apres 0.2.9
  assert.equal(versionAtLeast([0, 2, 10], [0, 2, 9]), true);
  assert.equal(versionAtLeast([0, 2, 9], [0, 2, 10]), false);
  assert.equal(versionAtLeast([0, 3, 0], [0, 2, 21]), true);
  assert.equal(versionAtLeast([1, 0, 0], [0, 9, 99]), true);
  assert.equal(versionAtLeast([0, 2, 21], [0, 2, 21]), true);
});

test("fonctions d'un boitier : les horaires a partir de 0.2.21, builds de test comprises ; version illisible = aucune", () => {
  const at = (fw: string): boolean | undefined => featuresOf(fw)[FEATURE.schedules];
  for (const fw of ["0.2.20", "0.2.16-stacks3test", "0.1.99", "0.2.9"]) assert.equal(at(fw), false, fw);
  for (const fw of ["0.2.21", "0.2.21-test171", "0.2.22", "0.3.0", "1.0.0"]) assert.equal(at(fw), true, fw);
  for (const fw of ["", "inconnue", "0.2"]) assert.equal(at(fw), false, `illisible : ${fw}`);
  // chaque fonction declaree est dite, oui ou non (le portail ne reste pas dans l'incertitude)
  assert.deepEqual(Object.keys(featuresOf("0.2.20")), FEATURES.map((f) => f.id));
});

test("le registre du portail : liste des horaires montree a un boitier 0.2.21, version requise a un 0.2.20", () => {
  registerDeviceFamily(family);
  const f = familyById(ROOT)!;
  const list = f.boxLists!.find((l) => l.id === SCHED_LIST_ID)!;
  assert.equal(list.requires, FEATURE.schedules);
  // la mise a jour du boitier est l'action que le portail propose a cote
  assert.equal(f.boxControls?.filter((c) => c.update).length, 1);
  // rien publie : comportement d'avant (rien ne bloque)
  assert.equal(missingFeature(f, BOX, list), null);
  status("0.2.20");
  assert.equal(boxState(ROOT, BOX)!.features.get(FEATURE.schedules), false);
  assert.equal(missingFeature(f, BOX, list)?.since, "0.2.21");
  const r = buildListWrite(f, BOX, SCHED_LIST_ID, []);
  assert.ok("error" in r);
  assert.match(r.error, /0\.2\.21/);
  // mis a jour en build de test de main : les horaires reviennent
  status("0.2.21-test171");
  assert.equal(boxState(ROOT, BOX)!.features.get(FEATURE.schedules), true);
  assert.equal(missingFeature(f, BOX, list), null);
});

test("aucune fonction n'est declaree pour une version posterieure a celle du firmware (PROJECT_VER)", () => {
  const cmake = readFileSync(join(here, "../../../firmware/CMakeLists.txt"), "utf8");
  const project = parseVersion(projectVersion(cmake));
  assert.ok(project, "PROJECT_VER lisible");
  for (const f of FEATURES) {
    const since = parseVersion(f.since);
    assert.ok(since, `${f.id} : since lisible (${f.since})`);
    assert.ok(versionAtLeast(project, since), `${f.id} : since ${f.since} posterieure au firmware ${projectVersion(cmake)}`);
  }
  // la garde sait echouer : une version a venir est refusee
  assert.equal(versionAtLeast(project, [project[0], project[1], project[2] + 1]), false);
  assert.throws(() => projectVersion("cmake_minimum_required(VERSION 3.16)"), /PROJECT_VER/);
});
