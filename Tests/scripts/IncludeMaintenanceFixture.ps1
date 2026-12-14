param([string]$Graph,[string]$Cli,[string]$Root)
$ErrorActionPreference='Stop';$enc=[Text.UTF8Encoding]::new($false);$nl=[Environment]::NewLine
function Assert($c,$m){if(!$c){throw $m}}
function Raw($p,$s){[IO.File]::WriteAllText("$Root/$p",[string]$s,$enc)}
function Save($p,$v){Raw $p ($v|ConvertTo-Json -Depth 30 -Compress)}
function Digest($p){$x=& $Cli stat --workspace $Root --path $p --hash --json|ConvertFrom-Json;Assert ($LASTEXITCODE -eq 0 -and $x.file.blake3) "hash $p";$x.file.blake3}
function Ref($p){[ordered]@{path=$p;blake3=(Digest $p)}}
function Pack($name,$m,$mode='full',$code=0,$reason=''){
 $p="im-$name-selection.json";Save $p $m
 $raw=[string](& $Graph --prepare-include-maintenance --workspace $Root --manifest $p --expect-manifest (Digest $p) --mode $mode);$rc=$LASTEXITCODE
 Raw "im-$name-result.json" $raw;$r=$raw|ConvertFrom-Json
 Assert ($rc -eq $code) "$name rc=$rc expected=$code $raw"
 if($reason){Assert ($r.reason -eq $reason) "reason $name $($r.reason) expected $reason"}
 if(!$code){Assert ($r.compilerObservationPasses -eq 4 -and $r.forcedIncludeSyntaxTested -and !$r.sourceInsertionCompiled -and !$r.workspaceSourceEditsPerformed -and !$r.approvalAuthority -and $r.requiresFullQualification) 'scope'}
 [pscustomobject]@{data=$r;bytes=$enc.GetByteCount($raw)+1}
}
$before=[IO.File]::ReadAllBytes("$Root/main.cpp");$sourceHash=Digest main.cpp
$m=[ordered]@{format='include-maintenance-selection-v1';workspace=$Root.Replace('\','/').ToLowerInvariant();release=(Ref plan.json);debug=(Ref debug-plan.json);source=(Ref main.cpp);symbol='discovered_value'}
$f=Pack ready $m;$c=Pack compact $m summary
Assert ($f.data.status -eq 'ready_for_native_approval' -and $f.data.selected.path -eq 'include/discovered.hpp' -and $f.data.nativeApprovalRequired -and $c.data.planBlake3 -eq $f.data.planBlake3 -and $c.bytes -lt $f.bytes) 'ready'
foreach($k in @('proposal','fullReview','compactReview')){
 $v=$f.data.$k;Assert ($v.blake3 -eq $c.data.$k.blake3 -and $null -eq $c.data.$k.content) 'compact binding'
 Raw "im-$k.bin" $v.content;Assert ((Digest "im-$k.bin") -eq $v.blake3) 'transport'
}
foreach($cfg in @('release','debug')){
 $x=$f.data.$cfg;Assert ($x.status -eq 'unique_tested_candidate' -and $x.passedCandidates -eq 1 -and $x.stableBlake3 -eq $c.data.$cfg.stableBlake3) 'stable decision'
 foreach($pass in @('first','second')){
  $v=$x.$pass;Raw "im-$cfg-$pass.json" $v.content
  Assert ((Digest "im-$cfg-$pass.json") -eq $v.blake3) 'compiler report'
  $r=$v.content|ConvertFrom-Json;Assert ($r.configuration.ToLowerInvariant() -eq $cfg -and $r.baseline.rootExitCode -ne 0 -and @($r.trials|Where-Object syntaxPassed).Count -eq 1 -and $r.suggestion.path -eq 'include/discovered.hpp') 'compiler trial'
 }
}
$legacy=Get-Content "$Root/discovery.json" -Raw|ConvertFrom-Json
Assert ($legacy.preview.proposalBlake3 -eq $f.data.proposal.blake3) 'legacy exact proposal'
try{
 Raw main.cpp ("int main(){return generated_value()==17?0:1;}"+$nl)
 $m.source=Ref main.cpp;$m.symbol='generated_value';$g=Pack generated $m
 Assert ($g.data.status -eq 'ready_for_native_approval' -and $g.data.selected.path -eq 'build/generated/configured.hpp') 'generated header'
 Raw main.cpp ("int main(){return measured_value()==17?0:1;}"+$nl)
 $m.source=Ref main.cpp;$m.symbol='measured_value';$r=Pack ambiguous $m summary
 Assert ($r.data.status -eq 'withheld' -and $r.data.release.status -eq 'ambiguous' -and $r.data.debug.status -eq 'ambiguous' -and $null -eq $r.data.proposal) 'ambiguity'
 Raw main.cpp ("int main(){return absent_value();}"+$nl)
 $m.source=Ref main.cpp;$m.symbol='absent_value';$r=Pack absent $m summary
 Assert ($r.data.status -eq 'withheld' -and $null -eq $r.data.planBlake3) 'absence'
 Raw main.cpp ("// prologue"+$nl+"int main(){return discovered_value()==17?0:1;}"+$nl)
 $m.source=Ref main.cpp;$m.symbol='discovered_value';$r=Pack anchor $m summary
 Assert ($r.data.status -eq 'withheld' -and $r.data.release.previewStatus -eq 'withheld' -and $null -eq $r.data.proposal) 'anchor'
 Raw include/config-alternate.hpp (("#pragma once","#ifdef _DEBUG","inline int discovered_value(){return 17;}","#endif","") -join $nl)
 [IO.File]::WriteAllBytes("$Root/main.cpp",$before);$m.source=Ref main.cpp
 $r=Pack disagreement $m summary
 Assert ($r.data.status -eq 'withheld' -and $r.data.release.status -eq 'unique_tested_candidate' -and $r.data.debug.status -eq 'ambiguous' -and $null -eq $r.data.selected) 'configuration disagreement'
}finally{[IO.File]::WriteAllBytes("$Root/main.cpp",$before);if(Test-Path "$Root/include/config-alternate.hpp"){Remove-Item -LiteralPath "$Root/include/config-alternate.hpp"}}
$m.source=Ref main.cpp;$r0=$m.release;$d0=$m.debug
$m.release=$d0;$m.debug=$r0;$r=Pack swapped $m summary 2 include_maintenance_configuration
$m.release=$r0;$m.debug=$r0;$r=Pack alias $m summary 2 include_maintenance_alias
$m.debug=$d0;$m.source=[ordered]@{path='main.cpp';blake3='1'*64};$r=Pack stale-source $m summary 2 coordination_reference_changed
$m.source=Ref main.cpp;$m.debug=[ordered]@{path=$d0.path;blake3='1'*64};$r=Pack stale-plan $m summary 2 coordination_reference_changed
Assert ((Digest main.cpp) -eq $sourceHash) 'source unchanged'
Save im-analysis.json ([ordered]@{format='wa20b-fixture-v1';fullBytes=$f.bytes;compactBytes=$c.bytes;planBlake3=$f.data.planBlake3;proposalBlake3=$f.data.proposal.blake3;generatedCandidate=$g.data.selected.path;withheld=4;refusals=4;compilerPasses=28;sourceUnchanged=$true})
'WA20b multi-configuration compiler preparation passed'
