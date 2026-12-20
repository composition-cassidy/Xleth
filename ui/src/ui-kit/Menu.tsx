import { createContext, useContext, useEffect, useId, useLayoutEffect, useRef, useState } from 'react';
import type { CSSProperties, KeyboardEvent as ReactKeyboardEvent, MouseEvent as ReactMouseEvent, ReactNode } from 'react';
import { createPortal } from 'react-dom';
import styles from './Menu.module.css';
import { useGhostExit, useMotionEnter } from './motion';
import { iconComponent } from './icons';
import { placeInViewport } from './placement';

const IcCheck = iconComponent('check');
const IcCaretRight = iconComponent('caret-right');

const SURFACE_ATTR = 'data-xleth-menu';
const ITEM_SELECTOR = '[role^="menuitem"]:not([aria-disabled="true"])';

// Open menus, oldest first. Escape belongs to the newest one only (a submenu closes before its parent).
const openMenus: object[] = [];

export interface MenuProps {
  /** Page position of the top-left corner (clientX / clientY); clamped into the viewport. */
  x: number;
  y: number;
  /** Outside press, Escape, Tab, and (for items that ask) selecting an item. */
  onClose: () => void;
  /** Accessible name of the menu. */
  label?: string;
  className?: string;
  /**
   * For a submenu: the x of its parent menu's left edge. When the menu does not fit to the
   * right of `x`, it opens to the LEFT of the parent instead (its right edge meets this x)
   * rather than being clamped back over the parent.
   */
  flipX?: number;
  /**
   * When the menu does not fit below `y`, its BOTTOM edge goes here instead. Default `y`: it
   * opens upward from the point it was asked for. A menu hung under a button passes the
   * button's top; a submenu passes its row's bottom.
   */
  flipY?: number;
  /** Set on a submenu: Escape and ArrowLeft call this (close only the submenu) instead of `onClose`. */
  onDismiss?: () => void;
  /** Put focus on the first item, not the surface (a submenu opened from the keyboard). */
  focusFirst?: boolean;
  /**
   * How it was asked for, which decides its motion channel (ui-kit/motion.css): `context` is a
   * right-click menu (in the edit loop: instant until the lively tier), `popover` (the default)
   * is a menu opened from a button.
   */
  kind?: 'popover' | 'context';
  children: ReactNode;
}

const CloseContext = createContext<(() => void) | null>(null);
/** Which row of this menu has its submenu open (one at a time). */
const SubContext = createContext<{ open: string | null; setOpen: (id: string | null) => void } | null>(null);

/**
 * A floating menu (context menu or popover list). It is a floating surface, so it alone
 * carries the hard offset shadow (DESIGN.md section 1). Keyboard: arrows, Home and End move
 * between items, Enter and Space select, Escape closes and returns focus to where it was.
 * Several menus may be open at once (a submenu is a second Menu): a press inside any menu
 * surface is never "outside".
 *
 * Placement (ui-kit/placement.ts): it opens at (x, y); with no room below it opens upward, with
 * no room to the right it flips or slides left, and it is never taller than the visible window
 * (it scrolls inside instead).
 */
export function Menu({
  x, y, onClose, label = 'Menu', className, flipX, flipY, onDismiss, focusFirst, kind = 'popover', children,
}: MenuProps) {
  const ref = useRef<HTMLDivElement>(null);
  const [pos, setPos] = useState<{ left: number; top: number; maxHeight?: number }>({ left: x, top: y });
  const [openSub, setOpenSub] = useState<string | null>(null);
  const enter = useMotionEnter(kind === 'context' ? 'context' : 'pop');
  useGhostExit(ref);
  const returnFocus = useRef<Element | null>(null);

  // Place it in the visible window, again whenever its own size changes (items can appear while
  // it is open) or the window does.
  useLayoutEffect(() => {
    const el = ref.current;
    if (!el) return undefined;
    const place = () => {
      // Layout size where there is one: the enter recipe scales the surface while this runs,
      // and a scaled box measures short.
      const r = el.getBoundingClientRect();
      const p = placeInViewport({
        x,
        y,
        width: el.offsetWidth || r.width,
        height: el.offsetHeight || r.height,
        // A submenu overlaps its parent by 2px; a right-click menu flips around the pointer.
        flipX: flipX !== undefined ? flipX + 2 : kind === 'context' ? x : undefined,
        flipY,
      });
      setPos((prev) => (prev.left === p.left && prev.top === p.top && prev.maxHeight === p.maxHeight
        ? prev
        : { left: p.left, top: p.top, maxHeight: p.maxHeight }));
    };
    place();
    window.addEventListener('resize', place);
    const ro = typeof ResizeObserver === 'undefined' ? null : new ResizeObserver(place);
    ro?.observe(el);
    return () => {
      window.removeEventListener('resize', place);
      ro?.disconnect();
    };
  }, [x, y, flipX, flipY, kind]);

  // Focus the surface on open so the arrow keys work, and give focus back on close.
  useEffect(() => {
    returnFocus.current = document.activeElement;
    const first = focusFirst ? ref.current?.querySelector<HTMLElement>(ITEM_SELECTOR) : null;
    (first ?? ref.current)?.focus({ preventScroll: true });
    return () => {
      const el = returnFocus.current as HTMLElement | null;
      if (el && typeof el.focus === 'function' && document.contains(el)) el.focus({ preventScroll: true });
    };
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  const me = useRef({}).current;
  useEffect(() => {
    openMenus.push(me);
    return () => { openMenus.splice(openMenus.indexOf(me), 1); };
  }, [me]);

  useEffect(() => {
    const onDown = (e: MouseEvent) => {
      if (onDismiss) return; // a submenu goes when its parent does
      const t = e.target as Element | null;
      if (t && typeof t.closest === 'function' && t.closest(`[${SURFACE_ATTR}]`)) return;
      onClose();
    };
    const onKey = (e: KeyboardEvent) => {
      if (e.key !== 'Escape' || openMenus[openMenus.length - 1] !== me) return;
      e.stopPropagation();
      (onDismiss ?? onClose)();
    };
    document.addEventListener('mousedown', onDown);
    window.addEventListener('keydown', onKey);
    return () => {
      document.removeEventListener('mousedown', onDown);
      window.removeEventListener('keydown', onKey);
    };
  }, [onClose, onDismiss, me]);

  const onKeyDown = (e: ReactKeyboardEvent<HTMLDivElement>) => {
    // React bubbles a portaled submenu's keys up to here: they are that menu's, not this one's.
    if (!ref.current?.contains(e.target as Node)) return;
    if (e.key === 'Tab') { e.preventDefault(); onClose(); return; }
    if (e.key === 'ArrowLeft' && onDismiss) { e.preventDefault(); onDismiss(); return; }
    const items = Array.from(ref.current.querySelectorAll<HTMLElement>(ITEM_SELECTOR));
    if (!items.length) return;
    const i = items.indexOf(document.activeElement as HTMLElement);
    let next = -1;
    if (e.key === 'ArrowDown') next = i < 0 ? 0 : (i + 1) % items.length;
    else if (e.key === 'ArrowUp') next = i < 0 ? items.length - 1 : (i - 1 + items.length) % items.length;
    else if (e.key === 'Home') next = 0;
    else if (e.key === 'End') next = items.length - 1;
    // focus() also scrolls the row into view when the menu is taller than the window.
    if (next >= 0) { e.preventDefault(); items[next].focus(); }
  };

  return createPortal(
    <CloseContext.Provider value={onClose}>
      <SubContext.Provider value={{ open: openSub, setOpen: setOpenSub }}>
        <div
          ref={ref}
          role="menu"
          aria-label={label}
          tabIndex={-1}
          {...{ [SURFACE_ATTR]: '' }}
          className={`${styles.menu}${className ? ` ${className}` : ''}`}
          {...enter}
          style={{
            left: pos.left,
            top: pos.top,
            maxHeight: pos.maxHeight,
            '--mo-origin': `${Math.max(0, x - pos.left)}px ${Math.max(0, y - pos.top)}px`,
          } as CSSProperties}
          onKeyDown={onKeyDown}
          onContextMenu={(e) => e.preventDefault()}
        >
          {children}
        </div>
      </SubContext.Provider>
    </CloseContext.Provider>,
    document.body,
  );
}

export interface MenuItemProps {
  children: ReactNode;
  /** Runs on click, Enter or Space. The menu closes afterwards unless `keepOpen`. */
  onSelect?: (e: ReactMouseEvent<HTMLButtonElement>) => void;
  /** Leading glyph (an icon element). */
  icon?: ReactNode;
  danger?: boolean;
  disabled?: boolean;
  /** When defined the item is a checkbox row and always reserves the check column. */
  checked?: boolean;
  /** Draws a trailing glyph (for example a chevron) and does not close the menu on select. */
  trailing?: ReactNode;
  keepOpen?: boolean;
  /** The command's key combo, printed dim at the right edge ("Ctrl + X"). Display only: the binding lives elsewhere. */
  shortcut?: string;
  onMouseEnter?: (e: ReactMouseEvent<HTMLButtonElement>) => void;
  /**
   * The items of a submenu. The row then opens it beside itself: on hover, click, Enter or
   * ArrowRight; ArrowLeft or Escape closes it again and focus returns to the row.
   */
  submenu?: ReactNode;
}

export function MenuItem({
  children, onSelect, icon, danger, disabled, checked, trailing, keepOpen, shortcut, onMouseEnter, submenu,
}: MenuItemProps) {
  const close = useContext(CloseContext);
  const sub = useContext(SubContext);
  const id = useId();
  const ref = useRef<HTMLButtonElement>(null);
  const [at, setAt] = useState<{ x: number; y: number; flipX: number; flipY: number; focusFirst: boolean } | null>(null);
  const hasSub = submenu !== undefined && submenu !== null;
  const subOpen = hasSub && at !== null && sub?.open === id;
  const role = checked === undefined ? 'menuitem' : 'menuitemcheckbox';
  const tail = hasSub ? <IcCaretRight size={14} /> : trailing;

  const openSubmenu = (focusFirst: boolean) => {
    const el = ref.current;
    if (!el || disabled) return;
    const row = el.getBoundingClientRect();
    const parent = el.closest(`[${SURFACE_ATTR}]`)?.getBoundingClientRect() ?? row;
    setAt({ x: row.right - 2, y: row.top, flipX: parent.left, flipY: row.bottom, focusFirst });
    sub?.setOpen(id);
  };

  return (
    <>
      <button
        ref={ref}
        type="button"
        role={role}
        aria-checked={checked}
        aria-disabled={disabled || undefined}
        aria-haspopup={hasSub ? 'menu' : undefined}
        aria-expanded={hasSub ? subOpen : undefined}
        tabIndex={-1}
        className={styles.item}
        data-danger={danger || undefined}
        data-open={subOpen || undefined}
        onMouseEnter={(e) => {
          onMouseEnter?.(e);
          if (hasSub) { if (!subOpen) openSubmenu(false); } else sub?.setOpen(null);
        }}
        onKeyDown={hasSub ? (e) => { if (e.key === 'ArrowRight') { e.preventDefault(); openSubmenu(true); } } : undefined}
        onClick={(e) => {
          if (disabled) return;
          if (hasSub) { openSubmenu(true); return; }
          onSelect?.(e);
          if (!keepOpen && !trailing) close?.();
        }}
      >
        {checked !== undefined ? (
          <span className={styles.lead} aria-hidden="true">{checked ? <IcCheck size={14} /> : null}</span>
        ) : icon ? (
          <span className={styles.lead} aria-hidden="true">{icon}</span>
        ) : null}
        <span className={styles.text}>{children}</span>
        {shortcut ? <span className={styles.shortcut} aria-hidden="true">{shortcut}</span> : null}
        {tail ? <span className={styles.trail} aria-hidden="true">{tail}</span> : null}
      </button>
      {subOpen && at ? (
        <Menu
          x={at.x}
          y={at.y}
          flipX={at.flipX}
          flipY={at.flipY}
          focusFirst={at.focusFirst}
          label={typeof children === 'string' ? children : undefined}
          onClose={close ?? (() => sub?.setOpen(null))}
          onDismiss={() => sub?.setOpen(null)}
        >
          {submenu}
        </Menu>
      ) : null}
    </>
  );
}

export function MenuSeparator() {
  return <div role="separator" className={styles.sep} />;
}

/** Arbitrary content (a slider, a select) inside a menu. A press inside it does not close the menu. */
export function MenuCustom({ children }: { children: ReactNode }) {
  return <div className={styles.custom} onMouseDown={(e) => e.stopPropagation()}>{children}</div>;
}
