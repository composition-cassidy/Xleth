// The Xleth UI kit (ui/DESIGN.md). Controls share one interaction grammar and
// never call IPC or the engine: callers decide what onChange / onCommit do.

export { formatValue, formatValueText, THIN_SPACE, MINUS } from './format';
export type { Unit, FormatOptions } from './format';
export { parseValue, parseSyncDivision, syncBeats, syncCodec, syncLabel } from './parse';
export type { Codec, SyncDivision } from './parse';
export {
  hintAttrs, resolveHint, VALUE_HINT_MODS, VALUE_HINT_MODS_NO_WHEEL, valueHintMods, HINT_REFRESH_EVENT, requestHintRefresh,
} from './hint';
export type { HintProps, HintRefreshDetail } from './hint';
export { dbTaperScale, linearScale, logScale, skewScale } from './valueScale';
export type { Scale } from './valueScale';
export { useValueDrag } from './useValueDrag';
export type { UseValueDragOptions } from './useValueDrag';
export { MOD_AMOUNT_PX, MOD_HINT_MODS, clampAmount, modRangeNorm, stepAmount, useModRing } from './modRing';
export type { ControlMod } from './modRing';

export { default as Knob } from './Knob';
export type { KnobProps } from './Knob';
export { default as NumberBox } from './NumberBox';
export type { NumberBoxProps } from './NumberBox';
export { default as Fader } from './Fader';
export type { FaderProps } from './Fader';
export { default as Slider } from './Slider';
export type { SliderProps } from './Slider';
export { default as Meter, MeterScale, meterWidth, visibleScaleMarks } from './Meter';
export type { MeterProps, MeterScaleMode, MeterScaleProps, MeterSubscribe } from './Meter';
export { default as FaderMeter } from './FaderMeter';
export type { FaderMeterProps } from './FaderMeter';

export { Button, IconButton } from './Button';
export type { ButtonProps, IconButtonProps } from './Button';
export { default as Toggle } from './Toggle';
export { Pearl } from './Pearl';
export type { PearlProps } from './Pearl';
export { pearlPlan, isHeard } from './pearlRules';
export type { PearlItem, PearlChange } from './pearlRules';
export { TextField } from './TextField';
export type { TextFieldProps } from './TextField';
export { Checkbox } from './Checkbox';
export type { CheckboxProps } from './Checkbox';
export { Progress } from './Progress';
export type { ProgressProps } from './Progress';
export type { ToggleProps } from './Toggle';
export { default as SegmentedControl } from './SegmentedControl';
export type { Segment, SegmentedControlProps } from './SegmentedControl';
export { default as Tabs } from './Tabs';
export type { TabItem, TabsProps } from './Tabs';
export { Toolbar, ToolbarSeparator } from './Toolbar';
export type { ToolbarProps } from './Toolbar';
export { PanelHeader, SectionHeader } from './Headers';
export { default as ScopeChip } from './ScopeChip';
export type { ScopeChipProps } from './ScopeChip';
export type { PanelHeaderProps, SectionHeaderProps } from './Headers';
export { default as EmptyState } from './EmptyState';
export type { EmptyStateProps } from './EmptyState';
export { default as Select, getSelectedOption } from './Select';
export type { SelectOption, SelectProps } from './Select';

export * from './device';

export * from './icons';

export { default as MotionDiv } from './MotionDiv';
export type { MotionDivProps } from './MotionDiv';
export {
  MOTION_TIERS, currentMotionTier, ghostExit, hadUserInput, lastInputWasKeyboard, motionEnabled,
  motionForcedFlat, motionMs, motionScrollBehavior, subscribeMotionTier, useAfterMount, useGhostExit,
  useMotionEnter,
} from './motion';
export type { GhostExitOptions, MotionChannel, MotionRecipe, MotionTier } from './motion';

export { Menu, MenuItem, MenuSeparator, MenuCustom } from './Menu';
export type { MenuProps, MenuItemProps } from './Menu';
export { placeInViewport, visibleViewport, VIEWPORT_MARGIN } from './placement';
export type { PlaceRequest, Placement, Viewport } from './placement';
export { default as Dialog, DialogText, DialogList, DialogListItem } from './Dialog';
export type { DialogProps } from './Dialog';
