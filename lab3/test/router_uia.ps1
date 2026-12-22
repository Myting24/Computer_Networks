$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $PSScriptRoot

Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes

$all = [System.Windows.Automation.AutomationElement]::RootElement
$cond = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::NameProperty, "Router")
$win = $null
foreach ($child in $all.FindAll([System.Windows.Automation.TreeScope]::Children, [System.Windows.Automation.Condition]::TrueCondition)) {
  if ($child.Current.ClassName -eq "#32770" -and $child.Current.Name -eq "Router") { $win = $child; break }
}
if ($null -eq $win) { "router window not found"; exit 1 }
"window: " + $win.Current.Name + " class=" + $win.Current.ClassName

$desc = $win.FindAll([System.Windows.Automation.TreeScope]::Descendants, [System.Windows.Automation.Condition]::TrueCondition)
"descendants: " + $desc.Count
foreach ($e in $desc) {
  $c = $e.Current
  $pat = ""
  try { if ($e.TryGetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern, [ref]$null)) { $pat += "Value " } } catch {}
  "{0,-22} id={1,-6} name=[{2}] class={3} patterns={4}" -f $c.ControlType.ProgrammaticName, $c.AutomationId, $c.Name, $c.ClassName, $pat
}
