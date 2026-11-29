#pragma once
/* Trace PERSISTANTE des gestes io : ce que les boutons captent, ce que la radio emet, et pourquoi un
 * appairage echoue. Elle vit dans un fichier SPIFFS, pas dans le journal tournant (/api/log, 16 Ko,
 * efface en quelques minutes par le bruit radio) : un essai fait par un testeur reste lisible a
 * distance des heures apres, et survit a un redemarrage. */
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

#define IO_TRACE_FILE     "/spiffs/io-trace.txt"
#define IO_TRACE_OLD_FILE "/spiffs/io-trace-old.txt"

/* Ajoute une ligne horodatee au tampon en memoire. N'ecrit PAS en flash : sans danger entre deux
 * copies d'une rafale radio (ecart de 14 ms). Une ligne trop longue est tronquee. */
void io_trace_event(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* Ecrit le tampon dans le fichier. A appeler en FIN de geste (jamais pendant une rafale). */
void io_trace_flush(void);

/* Lance l'ecriture differee du tampon (toutes les 2 s), pour les emissions qui ne peuvent pas
 * attendre une ecriture en fichier. Sans effet au deuxieme appel. */
void io_trace_start_autoflush(void);

/* Efface la trace (fichier courant et precedent). 0 si fait. */
int io_trace_clear(void);

#ifdef __cplusplus
}
#endif
