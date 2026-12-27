// SPDX-License-Identifier: Apache-2.0

export interface XmlNode {
  tag: string;
  attrs: Record<string, string>;
  children: XmlNode[];
  text: string;
  parent: XmlNode | null;
}

const VALID_ENTITY_RE = /^&(amp|lt|gt|quot|apos|#\d+|#x[0-9a-fA-F]+);/;

function decodeXmlEntities(raw: string, strict: boolean): string {
  let out = '';
  for (let i = 0; i < raw.length; i += 1) {
    const ch = raw[i]!;
    if (ch === '<' && strict) {
      throw new Error(`Unescaped '<' inside XML text/attribute: ${raw.slice(i, i + 24)}`);
    }
    if (ch !== '&') {
      out += ch;
      continue;
    }
    const rest = raw.slice(i);
    const m = VALID_ENTITY_RE.exec(rest);
    if (!m) {
      if (strict) {
        throw new Error(`Invalid or unescaped '&' entity in XML: ${rest.slice(0, 24)}`);
      }
      out += '&';
      continue;
    }
    const tok = m[1]!;
    if (tok === 'amp') out += '&';
    else if (tok === 'lt') out += '<';
    else if (tok === 'gt') out += '>';
    else if (tok === 'quot') out += '"';
    else if (tok === 'apos') out += "'";
    else if (tok.startsWith('#x')) out += String.fromCodePoint(parseInt(tok.slice(2), 16));
    else if (tok.startsWith('#')) out += String.fromCodePoint(parseInt(tok.slice(1), 10));
    i += m[0].length - 1;
  }
  return out;
}

function parseAttributes(attrText: string, strict: boolean): Record<string, string> {
  const attrs: Record<string, string> = {};
  const attrRe = /([A-Za-z_:][A-Za-z0-9_.:-]*)\s*=\s*("([^"]*)"|'([^']*)')/g;
  let consumed = '';
  let m: RegExpExecArray | null;
  while ((m = attrRe.exec(attrText)) !== null) {
    const name = m[1]!;
    if (strict && Object.prototype.hasOwnProperty.call(attrs, name)) {
      throw new Error(`Duplicate XML attribute '${name}'`);
    }
    const val = m[3] !== undefined ? m[3] : (m[4] ?? '');
    attrs[name] = decodeXmlEntities(val, strict);
    consumed += m[0];
  }
  if (strict) {
    const leftover = attrText.replace(attrRe, '').trim();
    if (leftover.length > 0) {
      throw new Error(`Malformed XML attributes remainder: '${leftover}'`);
    }
  }
  void consumed;
  return attrs;
}

export function parseXmlFragment(input: string, strict: boolean): XmlNode[] {
  const roots: XmlNode[] = [];
  const stack: XmlNode[] = [];
  let pos = 0;

  const appendText = (txt: string): void => {
    if (!txt) return;
    const decoded = decodeXmlEntities(txt, strict);
    const top = stack[stack.length - 1];
    if (top) {
      top.text += decoded;
    }
  };

  while (pos < input.length) {
    const lt = input.indexOf('<', pos);
    if (lt < 0) {
      appendText(input.slice(pos));
      break;
    }
    if (lt > pos) {
      appendText(input.slice(pos, lt));
    }

    if (input.startsWith('<![CDATA[', lt)) {
      const endCdata = input.indexOf(']]>', lt + 9);
      if (endCdata < 0) {
        throw new Error('Unterminated <![CDATA[ section');
      }
      const top = stack[stack.length - 1];
      if (top) {
        top.text += input.slice(lt + 9, endCdata);
      }
      pos = endCdata + 3;
      continue;
    }

    if (input.startsWith('<!--', lt)) {
      const endComment = input.indexOf('-->', lt + 4);
      if (endComment < 0) {
        throw new Error('Unterminated XML comment');
      }
      pos = endComment + 3;
      continue;
    }

    if (input.startsWith('<?', lt)) {
      const endPi = input.indexOf('?>', lt + 2);
      if (endPi < 0) {
        throw new Error('Unterminated XML processing instruction');
      }
      pos = endPi + 2;
      continue;
    }

    const gt = input.indexOf('>', lt + 1);
    if (gt < 0) {
      throw new Error(`Unterminated XML tag starting at offset ${lt}`);
    }

    const rawTagBody = input.slice(lt + 1, gt);
    if (rawTagBody.startsWith('/')) {
      const closeName = rawTagBody.slice(1).trim();
      const popped = stack.pop();
      if (!popped || popped.tag !== closeName) {
        throw new Error(`Mismatched closing tag </${closeName}> (expected </${popped?.tag ?? 'NONE'}>)`);
      }
      pos = gt + 1;
      continue;
    }

    const selfClosing = rawTagBody.endsWith('/');
    const cleanBody = selfClosing ? rawTagBody.slice(0, -1).trim() : rawTagBody.trim();
    const spaceIdx = cleanBody.search(/\s/);
    const tagName = spaceIdx >= 0 ? cleanBody.slice(0, spaceIdx) : cleanBody;
    const attrPart = spaceIdx >= 0 ? cleanBody.slice(spaceIdx) : '';
    if (!tagName) {
      throw new Error(`Empty tag name at offset ${lt}`);
    }

    const parent = stack[stack.length - 1] ?? null;
    const node: XmlNode = {
      tag: tagName,
      attrs: parseAttributes(attrPart, strict),
      children: [],
      text: '',
      parent,
    };
    if (parent) {
      parent.children.push(node);
    } else {
      roots.push(node);
    }

    const isHtmlVoid = !strict && /^(?:br|hr|img|input|meta|link)$/i.test(tagName);
    if (!selfClosing && !isHtmlVoid) {
      stack.push(node);
    }
    pos = gt + 1;
  }

  if (stack.length > 0) {
    throw new Error(`Unclosed XML tags: ${stack.map((n) => n.tag).join(' > ')}`);
  }

  return roots;
}

export function parseStrictSvg(svgText: string): XmlNode {
  const roots = parseXmlFragment(svgText.trim(), true);
  if (roots.length !== 1 || roots[0]!.tag !== 'svg') {
    throw new Error(`Expected single <svg> root element, got ${roots.length} roots`);
  }
  const root = roots[0]!;
  if (root.attrs['xmlns'] !== 'http://www.w3.org/2000/svg') {
    throw new Error(`Missing SVG xmlns attribute on root <svg>`);
  }

  const seenIds = new Set<string>();
  const visit = (n: XmlNode): void => {
    const id = n.attrs['id'];
    if (id) {
      if (seenIds.has(id)) {
        throw new Error(`Duplicate SVG id="${id}"`);
      }
      seenIds.add(id);
    }
    for (const ch of n.children) {
      visit(ch);
    }
  };
  visit(root);
  return root;
}

export function findAllXmlNodes(root: XmlNode, predicate: (node: XmlNode) => boolean): XmlNode[] {
  const out: XmlNode[] = [];
  const walk = (n: XmlNode): void => {
    if (predicate(n)) out.push(n);
    for (const c of n.children) walk(c);
  };
  walk(root);
  return out;
}

export function findXmlById(root: XmlNode, id: string): XmlNode | undefined {
  return findAllXmlNodes(root, (n) => n.attrs['id'] === id)[0];
}

// ============================================================================
// Lightweight W3C-Compatible DOM Shim for Headless Workspace Interaction Tests
// ============================================================================

function matchesSimpleSelector(el: TestDomElement, selector: string): boolean {
  const sel = selector.trim();
  if (!sel) return false;

  // Handle `tag[attr="val"]`, `[attr="val"]`, `[attr]`, `.className`, `#id`, `tag`
  if (sel.startsWith('.')) {
    const cls = sel.slice(1);
    return (el.getAttribute('class') ?? '').split(/\s+/).includes(cls);
  }
  if (sel.startsWith('#')) {
    return el.getAttribute('id') === sel.slice(1);
  }

  const tagAttrMatch = /^([a-zA-Z0-9_-]*)(?:\[([a-zA-Z0-9_:-]+)(?:="([^"]*)")?\])?$/.exec(sel);
  if (tagAttrMatch) {
    const [, tagPart, attrName, attrVal] = tagAttrMatch;
    if (tagPart && el.tagName.toLowerCase() !== tagPart.toLowerCase()) {
      return false;
    }
    if (attrName) {
      if (!el.hasAttribute(attrName)) return false;
      if (attrVal !== undefined && el.getAttribute(attrName) !== attrVal) return false;
    }
    return Boolean(tagPart || attrName);
  }

  return false;
}

export class TestDomEvent {
  public readonly type: string;
  public readonly bubbles: boolean;
  public target: TestDomElement | null = null;
  public currentTarget: unknown = null;
  public defaultPrevented = false;
  public button = 0;
  public buttons?: number;
  public clientX = 0;
  public clientY = 0;
  public offsetX = 0;
  public offsetY = 0;
  public deltaY = 0;
  public shiftKey = false;
  public altKey = false;
  public key = '';

  public constructor(type: string, init: Partial<TestDomEvent> = {}) {
    this.type = type;
    this.bubbles = init.bubbles ?? true;
    Object.assign(this, init);
  }

  public preventDefault(): void {
    this.defaultPrevented = true;
  }
}

export class TestDomEventTarget {
  protected readonly listeners = new Map<string, Set<(ev: unknown) => void>>();

  public addEventListener(type: string, listener: (ev: unknown) => void): void {
    let set = this.listeners.get(type);
    if (!set) {
      set = new Set();
      this.listeners.set(type, set);
    }
    set.add(listener);
  }

  public removeEventListener(type: string, listener: (ev: unknown) => void): void {
    this.listeners.get(type)?.delete(listener);
  }

  public listenerCount(type: string): number {
    return this.listeners.get(type)?.size ?? 0;
  }

  protected invokeListeners(event: TestDomEvent): void {
    event.currentTarget = this;
    const handlers = this.listeners.get(event.type);
    if (handlers) {
      for (const fn of [...handlers]) {
        fn(event);
      }
    }
  }
}

export class TestDomElement extends TestDomEventTarget {
  public readonly tagName: string;
  public readonly ownerDocument: TestDomDocument;
  public parentElement: TestDomElement | null = null;
  public children: TestDomElement[] = [];
  public scrollIntoViewCount = 0;
  public clientWidth = 0;
  public clientHeight = 0;
  private readonly attributes = new Map<string, string>();
  private textValue = '';

  public constructor(tagName: string, ownerDocument: TestDomDocument) {
    super();
    this.tagName = tagName;
    this.ownerDocument = ownerDocument;
  }

  public get className(): string {
    return this.attributes.get('class') ?? '';
  }

  public set className(val: string) {
    this.attributes.set('class', val);
  }

  public get textContent(): string {
    if (this.children.length === 0) {
      return this.textValue;
    }
    return this.textValue + this.children.map((c) => c.textContent).join('');
  }

  public set textContent(val: string) {
    this.children = [];
    this.textValue = val;
  }

  public set innerHTML(html: string) {
    for (const old of this.children) {
      old.parentElement = null;
    }
    this.children = [];
    this.textValue = '';
    this.ownerDocument.reconcileActiveElement();
    if (!html.trim()) {
      return;
    }
    const parsed = parseXmlFragment(html, false);
    const build = (xNode: XmlNode, parent: TestDomElement): void => {
      const child = this.ownerDocument.createElement(xNode.tag);
      for (const [k, v] of Object.entries(xNode.attrs)) {
        child.setAttribute(k, v);
      }
      child.textValue = xNode.text;
      parent.appendChild(child);
      for (const grand of xNode.children) {
        build(grand, child);
      }
    };
    for (const root of parsed) {
      build(root, this);
    }
  }

  public get innerHTML(): string {
    return this.textContent;
  }

  public setAttribute(name: string, value: string): void {
    this.attributes.set(name, String(value));
  }

  public getAttribute(name: string): string | null {
    return this.attributes.get(name) ?? null;
  }

  public hasAttribute(name: string): boolean {
    return this.attributes.has(name);
  }

  public appendChild(child: TestDomElement): TestDomElement {
    if (child.parentElement) {
      child.parentElement.children = child.parentElement.children.filter((c) => c !== child);
    }
    child.parentElement = this;
    this.children.push(child);
    return child;
  }

  public replaceChildren(...nodes: TestDomElement[]): void {
    for (const old of this.children) {
      old.parentElement = null;
    }
    this.children = [];
    this.textValue = '';
    for (const n of nodes) {
      this.appendChild(n);
    }
    this.ownerDocument.reconcileActiveElement();
  }

  public focus(): void {
    this.ownerDocument.activeElement = this;
  }

  public blur(): void {
    if (this.ownerDocument.activeElement === this) {
      this.ownerDocument.activeElement = this.ownerDocument.body;
    }
  }

  public querySelector(selector: string): TestDomElement | null {
    return this.querySelectorAll(selector)[0] ?? null;
  }

  public querySelectorAll(selector: string): TestDomElement[] {
    const results: TestDomElement[] = [];
    const walk = (node: TestDomElement): void => {
      for (const ch of node.children) {
        if (matchesSimpleSelector(ch, selector)) {
          results.push(ch);
        }
        walk(ch);
      }
    };
    walk(this);
    return results;
  }

  public dispatchEvent(event: TestDomEvent): boolean {
    event.target = this;
    let cur: TestDomElement | null = this;
    let topVisited: TestDomElement | null = null;
    while (cur) {
      topVisited = cur;
      cur.invokeListeners(event);
      if (!event.bubbles) {
        return !event.defaultPrevented;
      }
      cur = cur.parentElement;
    }
    if (
      event.bubbles &&
      (topVisited === this.ownerDocument.body || topVisited === this.ownerDocument.head)
    ) {
      this.ownerDocument.notifyBubbledEvent(event);
    }
    return !event.defaultPrevented;
  }

  public scrollIntoView(): void {
    this.scrollIntoViewCount += 1;
  }
}

export class TestDomWindow extends TestDomEventTarget {
  public dispatchEvent(event: TestDomEvent): boolean {
    this.invokeListeners(event);
    return !event.defaultPrevented;
  }
}

export class TestDomDocument extends TestDomEventTarget {
  public readonly head: TestDomElement;
  public readonly body: TestDomElement;
  public readonly defaultView: TestDomWindow;
  public activeElement: TestDomElement;

  public constructor() {
    super();
    this.head = new TestDomElement('head', this);
    this.body = new TestDomElement('body', this);
    this.defaultView = new TestDomWindow();
    this.activeElement = this.body;
  }

  public createElement(tagName: string): TestDomElement {
    return new TestDomElement(tagName, this);
  }

  public dispatchEvent(event: TestDomEvent): boolean {
    this.notifyBubbledEvent(event);
    return !event.defaultPrevented;
  }

  public notifyBubbledEvent(event: TestDomEvent): void {
    this.invokeListeners(event);
    if (event.bubbles) {
      this.defaultView.dispatchEvent(event);
    }
  }

  public reconcileActiveElement(): void {
    let cur: TestDomElement | null = this.activeElement;
    while (cur) {
      if (cur === this.body || cur === this.head) {
        return;
      }
      cur = cur.parentElement;
    }
    this.activeElement = this.body;
  }
}

export function createTestDomContainer(): {
  doc: TestDomDocument;
  container: HTMLElement;
  rawContainer: TestDomElement;
} {
  const doc = new TestDomDocument();
  const rawContainer = doc.createElement('div');
  doc.body.appendChild(rawContainer);
  return {
    doc,
    container: rawContainer as unknown as HTMLElement,
    rawContainer,
  };
}
