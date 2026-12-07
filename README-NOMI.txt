Hexa Studios - pulizia dei nomi interni

Le funzioni locali per ESP, mira, lettura della scena, skin, diagnostica,
rendering e controllo LOS hanno ora nomi descrittivi con prefisso hexa_.
Esempi: hexa_esp_render, hexa_update_aim_assist,
hexa_read_scene_snapshot e hexa_draw_player_skeleton.

Sono stati rivisti 269 nomi di helper nei due passaggi di pulizia.
I messaggi diagnostici che citavano aa_tick, sa_tick, trigger_tick e draw_esp
ora riportano i nomi aggiornati. I nomi gia' descrittivi delle API interne
restano invariati. Le stringhe usate per tipi Unity, percorsi, chiavi di
configurazione e messaggi tra menu e codice sono dati funzionali: cambiarle
senza un motivo introdurrebbe errori. Menu, launcher e offset sono invariati.

Verifiche: build_port.bat, test_aim.bat e --selftest --no-pause completati.
Il funzionamento in una partita non e' stato verificato in questa sessione.
