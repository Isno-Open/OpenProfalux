// Lit les sources de l'interface (gabarits et scripts) pour l'essai i18n.test.ts : les textes passes a t(), et ceux qui
// n'y passent pas. Rien de ce fichier ne part dans app.js. Lecture par l'arbre de syntaxe de Vue et de TypeScript, pas
// par expressions regulieres : un texte se voit ou qu'il soit (noeud, attribut, liaison, ternaire, gabarit de chaine).
import { readFileSync, readdirSync } from 'node:fs';
import { join, relative } from 'node:path';
import ts from 'typescript';
import { parse, type SFCTemplateBlock } from 'vue/compiler-sfc';

export interface Found { where: string; text: string }
export interface Scan {
  used: Set<string>;       // les cles passees a t()
  hardcoded: Found[];      // textes visibles hors de t()
  frozen: Found[];         // t() evalue au chargement du module ou a l'ouverture de l'ecran : ne suit pas la langue
  exempted: Set<string>;   // les exceptions declarees qui ont servi
}
export interface ScanOptions {
  technical: ReadonlySet<string>;    // mots identiques dans toutes les langues (MQTT, kHz, noms propres)
  exceptions: ReadonlySet<string>;   // valeurs entieres qui ne sont pas des textes affiches (fil, fichiers)
  sourceWords: ReadonlySet<string>;  // mots propres a la langue source, tires du dictionnaire
}

type TemplateNode = NonNullable<SFCTemplateBlock['ast']>['children'][number];
type ElementNode = Extract<TemplateNode, { tag: string }>;
type Prop = ElementNode['props'][number];
/* Valeurs de l'arbre de Vue (NodeTypes), et la sorte de texte attendue a cet endroit. */
const NODE = { element: 1, text: 2, interpolation: 5, attribute: 6, directive: 7 } as const;
/* Directives de Vue, par leur nom dans l'arbre (v-for : « for »). */
const DIRECTIVE = { on: 'on', if: 'if', elseIf: 'else-if', for: 'for', slot: 'slot', model: 'model', show: 'show', html: 'html' } as const;
const PLACE = { visible: 'visible', code: 'code' } as const;
type Place = (typeof PLACE)[keyof typeof PLACE];

/* Attributs qui ne portent jamais de texte lu : tous les autres sont controles, y compris ceux qu'on ajoutera. */
const PLUMBING_ATTRS = new Set([
  'class', 'style', 'id', 'type', 'href', 'target', 'rel', 'role', 'control', 'autocomplete', 'spellcheck', 'accept', 'height', 'size',
  'viewbox', 'viewBox', 'd', 'fill', 'stroke', 'stroke-width', 'stroke-linecap', 'transform', 'aria-hidden', 'key', 'ref', 'tabindex', 'draggable',
  'min', 'max', 'step', 'rows', 'width', 'x', 'y', 'rx', 'name', 'src', 'for', 'value', 'model-value', 'route', 'icon', 'tone', 'variant',
]);
const PLUMBING_DIRECTIVES = new Set<string>(Object.values(DIRECTIVE));
const WORD = /\p{L}+/gu;
/* Dans un script, ce qui a la forme d'une phrase ou d'un libelle : accent, deux mots, ou une majuscule en tete. */
const LOOKS_WRITTEN = /[À-ÿœŒ«»…’]|\p{L}[,;:.!?]? +\p{L}|^\p{Lu}\p{Ll}+/u;

/* Un chemin, un fichier, un type MIME, une cle : « /api/volet/type », « openprofalux-journal.txt », « volet_test ». */
const IDENTIFIER = /^[a-z0-9/_.-]*[a-z0-9-][/_.][a-z0-9_][a-z0-9/_.-]*$|^\/[a-z0-9/_-]*$/;

/* La ponctuation du francais, sans un mot autour : « {{ nom }} : {{ valeur }} », des guillemets. */
const FRENCH_MARKS = /[«»]| [:;?!](?= |$)/;

const words = (text: string): string[] => text.match(WORD) ?? [];

export function sourceFiles(dir: string): string[] {
  return readdirSync(dir, { withFileTypes: true }).flatMap(e => (e.isDirectory() ? sourceFiles(join(dir, e.name)) : [join(dir, e.name)]));
}

export function scan(root: string, files: readonly string[], options: ScanOptions): Scan {
  const out: Scan = { used: new Set(), hardcoded: [], frozen: [], exempted: new Set() };
  const isTechnical = (text: string): boolean => !FRENCH_MARKS.test(text) && words(text).every(w => w.length < 2 || options.technical.has(w));

  function check(text: string, place: Place, where: string): void {
    if (isTechnical(text)) return;
    if (place === PLACE.code && IDENTIFIER.test(text)) return;
    if (place === PLACE.code && !LOOKS_WRITTEN.test(text) && !FRENCH_MARKS.test(text) && !words(text).some(w => options.sourceWords.has(w))) return;
    if (options.exceptions.has(text)) { out.exempted.add(text); return; }
    out.hardcoded.push({ where, text: text.trim() });
  }

  function script(code: string, file: string, firstLine: number, place: Place): void {
    /* Une expression de gabarit entre parentheses : un objet litteral ne se lit pas comme un bloc. */
    const src = ts.createSourceFile(file, place === PLACE.visible ? `(${code})` : code, ts.ScriptTarget.Latest, true, ts.ScriptKind.TS);
    const at = (n: ts.Node): string => `${file}:${firstLine + src.getLineAndCharacterOfPosition(n.getStart(src)).line}`;
    const isComparison = (n: ts.Node): boolean => ts.isBinaryExpression(n)
      && [ts.SyntaxKind.EqualsEqualsEqualsToken, ts.SyntaxKind.ExclamationEqualsEqualsToken, ts.SyntaxKind.InKeyword].includes(n.operatorToken.kind);
    const isLiteral = (n: ts.Node): n is ts.StringLiteralLike => ts.isStringLiteralLike(n);

    function key(n: ts.Expression): void {
      if (isLiteral(n)) out.used.add(n.text);
      else if (ts.isConditionalExpression(n)) { visit(n.condition, false); key(n.whenTrue); key(n.whenFalse); }
      else out.hardcoded.push({ where: at(n), text: `cle de t() illisible : ${n.getText(src)}` });
    }
    function visit(n: ts.Node, lazy: boolean): void {
      if (ts.isImportDeclaration(n) || ts.isExportDeclaration(n) || ts.isTypeNode(n) || ts.isInterfaceDeclaration(n)
        || ts.isTypeAliasDeclaration(n) || ts.isModuleDeclaration(n)) return;
      if (ts.isCallExpression(n) && ts.isIdentifier(n.expression) && n.expression.text === 't' && n.arguments[0]) {
        const [first, ...rest] = n.arguments;
        key(first);
        if (!lazy) out.frozen.push({ where: at(n), text: first.getText(src) });
        for (const a of rest) visit(a, lazy);
        return;
      }
      if (ts.isNewExpression(n) && n.expression.getText(src) === 'Error') return;      // pour le developpeur, jamais affiche
      if (ts.isPropertyAssignment(n)) { visit(n.initializer, lazy); return; }           // la cle n'est pas un texte
      if (ts.isElementAccessExpression(n)) { visit(n.expression, lazy); if (!isLiteral(n.argumentExpression)) visit(n.argumentExpression, lazy); return; }
      if (isComparison(n)) { ts.forEachChild(n, c => { if (!isLiteral(c)) visit(c, lazy); }); return; }
      if (isLiteral(n)) { check(n.text, place, at(n)); return; }
      if (ts.isTemplateExpression(n)) {
        check([n.head.text, ...n.templateSpans.map(s => s.literal.text)].join('\u0000'), place, at(n));
        for (const s of n.templateSpans) visit(s.expression, lazy);
        return;
      }
      const inside = lazy || ts.isFunctionLike(n);
      ts.forEachChild(n, c => visit(c, inside));
    }
    /* Un gabarit est relu a chaque rendu : t() y suit la langue. */
    visit(src, place === PLACE.visible);
  }

  function prop(p: Prop, file: string): void {
    if (p.type === NODE.attribute) {
      if (p.value && !PLUMBING_ATTRS.has(p.name)) check(p.value.content, PLACE.visible, `${file}:${p.loc.start.line}`);
      return;
    }
    if (!p.exp) return;
    const name = p.arg && 'content' in p.arg ? p.arg.content : p.name;
    const plumbing = PLUMBING_DIRECTIVES.has(p.name) || PLUMBING_ATTRS.has(name);
    /* « item in list » et « { text } » ne sont pas des expressions : la boucle est lue par sa source seule. */
    if (p.name === DIRECTIVE.slot) return;
    const code = p.name === DIRECTIVE.for ? p.exp.loc.source.replace(/^[\s\S]*?\s(?:in|of)\s/, '') : p.exp.loc.source;
    script(plumbing ? `(() => { return (${/^[^(]*;/.test(code) ? `() => { ${code} }` : code}); })` : code, file, p.exp.loc.start.line, plumbing ? PLACE.code : PLACE.visible);
  }
  function template(nodes: readonly TemplateNode[], file: string): void {
    for (const n of nodes) {
      const where = `${file}:${n.loc.start.line}`;
      if (n.type === NODE.text && 'content' in n && typeof n.content === 'string') check(n.content, PLACE.visible, where);
      else if (n.type === NODE.interpolation && 'content' in n && typeof n.content === 'object') script(n.content.loc.source, file, n.loc.start.line, PLACE.visible);
      else if (n.type === NODE.element && 'tag' in n) { for (const p of n.props) prop(p, file); template(n.children, file); }
    }
  }

  for (const path of files) {
    const file = relative(root, path), code = readFileSync(path, 'utf8');
    if (!path.endsWith('.vue')) { script(code, file, 1, PLACE.code); continue; }
    const { descriptor } = parse(code, { filename: path });
    for (const block of [descriptor.script, descriptor.scriptSetup]) if (block) script(block.content, file, block.loc.start.line, PLACE.code);
    if (descriptor.template?.ast) template(descriptor.template.ast.children, file);
  }
  return out;
}
