# Reguli de lucru pentru proiectul C/POSIX

- Editează în acest folder de pe Windows. Compilează, rulează și testează exclusiv în Linux prin WSL. Prefixează fiecare comandă de build sau execuție cu `wsl`, inclusiv după `&&`. Exemple: `wsl make`, `wsl make tsan`, `wsl ./app`.
- Scrie cod C11/POSIX complet, fără TODO-uri sau implementări provizorii. Makefile-ul activează interfețele POSIX.1-2008. Eliberează resursele și așteaptă terminarea firelor înainte de a distruge obiectele pe care le folosesc.
- Verifică fiecare apel de sistem și fiecare operație pthread care poate eșua. Folosește `DIE(condiție_de_eroare, mesaj)` din `utils.h` pentru erori fatale. Aplică convenția fiecărei funcții. De exemplu, verifică `fd == -1` după `open` și `ptr == MAP_FAILED` după `mmap`. Tratează explicit transferurile parțiale, EOF și erorile recuperabile unde este cazul.
- Funcțiile pthread care întorc un cod de eroare îl comunică direct. Pune acel cod în `errno` înainte de diagnostic. De exemplu, `DIE((errno = pthread_mutex_lock(&mutex)) != 0, "pthread_mutex_lock");`. Dacă funcția are și rezultate așteptate precum `ETIMEDOUT`, tratează-le înainte de `DIE`.
- Protejează starea mutabilă partajată cu un mutex. Pentru a aștepta o schimbare, folosește o variabilă de condiție și verifică predicatul în buclă `while`, sub același mutex. Actualizează predicatul sub mutex și notifică firele cu `pthread_cond_signal` sau `pthread_cond_broadcast`. Evită busy-waiting-ul.
- Folosește `log_msg("format", ...)` pentru mesaje complete pe `stderr`. Funcția adaugă timestampul în milisecunde și caracterul de linie nouă.
- După fiecare modificare rulează din acest folder `wsl make && wsl make tsan`. Repară singur orice warning, eroare de compilare sau cursă de date raportată și repetă ambele comenzi. Exercită căile concurente cu intrări reprezentative. Pentru argumente folosește, de exemplu, `wsl make tsan ARGS="4"`. Verifică memoria și comportamentul nedefinit cu `wsl make asan`.
- Sursele C user-space formează o singură aplicație, linkată cu `-lbpf -lelf -lz`. Build-ul normal produce `app`, iar țintele cu sanitizatoare compilează și rulează `app-asan` și `app-tsan`. Cât timp lipsesc sursele user-space, țintele verifică `utils.h` cu o probă temporară.

## eBPF și libbpf CO-RE (Linux x86)

- Compilează fiecare `*.bpf.c` separat cu `clang -O2 -g -target bpf -D__TARGET_ARCH_x86 -I. -c nume.bpf.c -o nume.bpf.o`. Include `vmlinux.h` din proiect. Păstrează obiectul BPF separat de executabilul care îl încarcă. Aplică ASan, UBSan și TSan exclusiv surselor user-space. Nu transmite `-fsanitize=thread` sau `-fsanitize=address` compilatorului BPF.
- Verifică imediat rezultatul fiecărui `bpf_map_lookup_elem()` pentru `NULL`, înainte de orice acces. Verifică și rezultatul `bpf_ringbuf_reserve()`, apoi finalizează fiecare rezervare reușită prin `submit` sau `discard`. Folosește numai bucle strict mărginite, cu o limită mică și constantă pentru `#pragma unroll` sau cu un număr maxim explicit de iterații pentru `bpf_loop`.
- Citește memoria externă numai prin `BPF_CORE_READ()` pentru câmpuri de kernel cu relocări CO-RE, `bpf_probe_read_kernel()` pentru alte citiri din kernel și `bpf_probe_read_user()` pentru memoria procesului. Accesează stiva proprie, valorile din hărți și rezervările ring buffer în limitele validate de verifier. Folosește helperii BPF în kernel și `DIE` în user-space.
- Include în fiecare `*.bpf.c` declarația `char LICENSE[] SEC("license") = "GPL";`. Compilează în WSL ca utilizator obișnuit. Rulează cu `sudo` orice loader eBPF, de exemplu `wsl sudo ./app`. Când există surse BPF în folder, `wsl make tsan` și `wsl make asan` pornesc loaderul cu `sudo`. Pentru un loader care folosește un obiect extern, transmite explicit `SUDO=sudo` acestor ținte.

## Reguli obligatorii pentru tot restul proiectului

1. **English Technical Artifacts.** Scrie toate comentariile din cod și întregul conținut al fișierelor `PLAN.md`, `AI_LOG.md` și `README.md` în engleză clară și concisă, potrivită pentru prezentarea finală.
2. **Explain Every Change (No Black-Box Code).** După fiecare task implementat, explică în 4–6 puncte ce ai modificat, de ce ai ales soluția și ce compromis implică. Descrie traseul concret al datelor între kernel (eBPF) și user-space: cine produce datele, cum le transmite și cine le consumă. Dacă taskul nu implică un astfel de transfer, precizează acest lucru. Formulează explicația astfel încât utilizatorul să poată prezenta decizia și funcționarea codului în fața juriului.
3. **Maintain `AI_LOG.md` per Feature.** După fiecare funcționalitate terminată și testată, adaugă la sfârșitul `AI_LOG.md` o intrare în engleză. Înlocuiește textul dintre paranteze drepte cu detaliile funcționalității. Atribuie verificările manuale persoanei care le-a făcut și consemnează numai verificări efectuate.

   ```markdown
   ### [Feature Name]

   **Problem & Design Thinking:** [Describe the problem, the chosen architecture, and why the BPF map type fits the access pattern, if applicable.]

   **How AI Was Used:** [Summarize the prompt or role, what the agent generated, and what was manually adjusted or checked. Identify who performed each check.]

   **Verification:** [Record the exact test command or commands, including WSL prefixes and arguments, and the observed result.]
   ```
