my $pi=3.14159265; my $tr='';
for my $r (190,330,470,610,750,890) { my $w=$r==610?9:4; my $o=$r==610?.95:.4; $tr.="<circle cx='512' cy='900' r='$r' fill='none' stroke='#2fd0ff' stroke-width='$w' opacity='$o'/>"; }
for my $a (20,45,70,90,110,135,160) { my($c,$s)=(cos($a*$pi/180),sin($a*$pi/180)); $tr.=sprintf "<line x1='%d' y1='%d' x2='%d' y2='%d' stroke='#2fd0ff' stroke-width='4' opacity='.35'/>",512+190*$c,900-190*$s,512+890*$c,900-890*$s; }
my $teeth=''; my @u=([206,632,30,62],[240,637,30,50],[274,641,32,66],[310,643,28,44],[342,643,27,40],[373,641,25,34],[402,637,23,28]);
$teeth.="<path d='M$_->[0] $_->[1] h$_->[2] l-".int($_->[2]*.55)." $_->[3] z'/>" for @u;
my @l=([236,752,26,-50],[268,757,27,-42],[302,757,26,-54],[334,751,24,-38],[364,742,22,-32]); $teeth.="<path d='M$_->[0] $_->[1] h$_->[2] l-".int($_->[2]*.5)." $_->[3] z'/>" for @l;
my $rib=''; for my $i (0..4){ my $y=600+$i*52; my $x=592+$i*4; $rib.="<path d='M$x $y q90 40 ".(170+$i*8)." -34' />"; }
my $dr=''; for my $i (0..6){ my $x=430+$i*66; my $y=$i<4?372-$i*22:306+($i-3)*13; $dr.="<path d='M$x $y q26 46 ".(70-$i*3)." ".(118-$i*9)."'/>"; }
my $dots=''; for (['560','330'],['516','404'],['604','404']) { $dots.="<circle cx='$_->[0]' cy='$_->[1]' r='62' fill='url(#lz)'/><circle cx='$_->[0]' cy='$_->[1]' r='19' fill='#ff2a1c'/><circle cx='$_->[0]' cy='$_->[1]' r='8' fill='#ffe0d0'/>"; }
my $head="M196 628 C176 596 182 548 214 508 C262 440 372 330 520 262 C676 194 856 206 944 310 C986 362 980 432 916 450 C842 470 760 462 700 500 C650 532 612 560 590 606 C566 690 500 772 400 786 C330 796 262 790 238 764 L228 742 C300 764 388 752 430 706 C452 680 458 656 450 634 C372 652 280 646 196 628 Z";
print <<"H";
<!DOCTYPE html><html><body style="margin:0;background:#000;overflow:hidden"><svg width="1024" height="1024" viewBox="0 0 1024 1024" xmlns="http://www.w3.org/2000/svg">
<defs>
<radialGradient id="bg" cx=".5" cy=".45" r=".75"><stop offset="0" stop-color="#0d4150"/><stop offset=".55" stop-color="#052029"/><stop offset="1" stop-color="#010507"/></radialGradient>
<linearGradient id="hd" x1=".3" y1="0" x2=".6" y2="1"><stop offset="0" stop-color="#3a5a4c"/><stop offset=".22" stop-color="#14241f"/><stop offset=".6" stop-color="#060c0b"/><stop offset="1" stop-color="#020404"/></linearGradient>
<radialGradient id="lz"><stop offset="0" stop-color="#ff3020" stop-opacity=".95"/><stop offset=".4" stop-color="#ff1a10" stop-opacity=".4"/><stop offset="1" stop-color="#ff0000" stop-opacity="0"/></radialGradient>
<linearGradient id="bt" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#010507" stop-opacity="0"/><stop offset=".55" stop-color="#010507" stop-opacity=".93"/><stop offset="1" stop-color="#010507"/></linearGradient>
<linearGradient id="tx" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#f2fff0"/><stop offset=".5" stop-color="#b4f07a"/><stop offset="1" stop-color="#4c9c2c"/></linearGradient>
<linearGradient id="rim" x1="0" y1="0" x2="1" y2="0"><stop offset="0" stop-color="#d9ff8a"/><stop offset=".6" stop-color="#93ef4e"/><stop offset="1" stop-color="#2f8f4a"/></linearGradient>
<filter id="gl" x="-30%" y="-30%" width="160%" height="160%"><feGaussianBlur stdDeviation="16"/></filter><filter id="s" x="-30%" y="-30%" width="160%" height="160%"><feGaussianBlur stdDeviation="7"/></filter>
<clipPath id="c"><path d="$head"/></clipPath></defs>
<rect width="1024" height="1024" fill="url(#bg)"/><g>$tr</g><circle cx="512" cy="900" r="610" fill="none" stroke="#5fe4ff" stroke-width="26" opacity=".45" filter="url(#gl)"/>
<g fill="#d8fbff"><circle cx="112" cy="330" r="17"/><circle cx="182" cy="262" r="12"/><circle cx="896" cy="574" r="14"/></g>
<path d="M590 600 C640 500 760 450 850 450 C830 560 850 760 900 1024 L560 1024 C600 880 560 720 590 590 Z" fill="#050b0a" stroke="#4fae48" stroke-width="5"/>
<g fill="none" stroke="#3d8a45" stroke-width="13" opacity=".6" stroke-linecap="round">$rib</g>
<path d="$head" fill="none" stroke="#7dff4a" stroke-width="26" opacity=".6" filter="url(#gl)"/>
<path d="$head" fill="url(#hd)"/>
<g clip-path="url(#c)"><g fill="none" stroke="#79b58a" stroke-width="8" opacity=".3" stroke-linecap="round">$dr</g>
<path d="M330 408 C440 326 570 266 700 250 C650 284 500 320 330 408 Z" fill="#eafff0" opacity=".75" filter="url(#s)"/><path d="M770 250 C830 252 890 276 918 318 C880 290 830 272 770 250 Z" fill="#eafff0" opacity=".6" filter="url(#s)"/><path d="M250 500 C270 470 300 440 322 420" fill="none" stroke="#eafff0" stroke-width="10" opacity=".5" filter="url(#s)" stroke-linecap="round"/>
<path d="M222 560 C300 520 420 520 560 470 C680 430 800 420 940 400" fill="none" stroke="#86c894" stroke-width="7" opacity=".45"/>
<path d="M210 596 C300 570 400 590 470 560 M470 560 C520 600 520 680 470 734" fill="none" stroke="#86c894" stroke-width="8" opacity=".45"/></g>
<path d="$head" fill="none" stroke="url(#rim)" stroke-width="8" stroke-linejoin="round"/>
<g fill="#e9f5e4" stroke="#0a1210" stroke-width="3" stroke-linejoin="round">$teeth</g>
<g stroke="#ff3a2a" opacity=".6" stroke-width="5"><line x1="560" y1="330" x2="1060" y2="-95"/><line x1="516" y1="404" x2="1116" y2="-106"/><line x1="604" y1="404" x2="1104" y2="-21"/></g>$dots
<rect y="740" width="1024" height="284" fill="url(#bt)"/>
<g font-family="Bahnschrift,Arial Black" font-weight="700" text-anchor="middle" font-size="250"><text x="512" y="982" textLength="800" lengthAdjust="spacingAndGlyphs" fill="#7dff4a" opacity=".55" filter="url(#gl)">AVP2</text><text x="512" y="982" textLength="800" lengthAdjust="spacingAndGlyphs" fill="url(#tx)" stroke="#06200a" stroke-width="12" paint-order="stroke" stroke-linejoin="round">AVP2</text></g>
</svg></body></html>
H
