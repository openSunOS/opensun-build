\ Copyright 2026 The OpenSun Authors.
\ This file and its contents are supplied under the terms of the
\ Common Development and Distribution License ("CDDL"), version 1.0.
\
\ OpenSun loader brand: select with loader_brand="opensun".

2 brandX ! 1 brandY ! \ Initialize brand placement defaults

: brand+ ( x y c-addr/u -- x y' )
	2swap 2dup at-xy 2swap \ position the cursor
	type \ print to the screen
	1+ \ increase y for next time we're called
;

: brand ( x y -- ) \ "OpenSun" logo in B/W (6 rows x 42 columns)
	s"   ___                   ____              " brand+
	s"  / _ \ _ __   ___ _ __ / ___| _   _ _ __  " brand+
	s" | | | | '_ \ / _ \ '_ \\___ \| | | | '_ \ " brand+
	s" | |_| | |_) |  __/ | | |___) | |_| | | | |" brand+
	s"  \___/| .__/ \___|_| |_|____/ \__,_|_| |_|" brand+
	s"       |_|                                 " brand+
	2drop
;
