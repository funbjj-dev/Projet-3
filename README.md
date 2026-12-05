# ocsh

`ocsh` est un mini-shell en C pour Linux. Il interprète des commandes, lance des programmes externes et relie leurs entrées et sorties avec des redirections ou des pipes. Le projet illustre les processus, les descripteurs de fichiers et les signaux étudiés en systèmes d’exploitation.

## Compiler et lancer

Il faut un terminal Linux, un compilateur C17, GNU Readline et `make`. Sous Ubuntu, ces outils sont fournis par les paquets `build-essential` et `libreadline-dev`. Readline gère la saisie interactive, l’historique et la complétion.

À la racine du dépôt, lancez les commandes suivantes.

```sh
make -C code
./code/ocsh
```

Tapez `quit` ou utilisez `Ctrl+D` sur une ligne vide pour quitter. Pour exécuter le script d’exemple ou une commande ponctuelle, lancez l’une des commandes suivantes.

```sh
./code/ocsh code/exemple.ocsh
./code/ocsh -c 'say un -> wc -w'
```

`make -C code clean` supprime l’exécutable et les fichiers objets.

## Commandes

| Commande | Comportement |
|---|---|
| `go [répertoire]` | Change le répertoire du shell. Sans argument, utilise `HOME`. `go -` revient au répertoire précédent. |
| `quit [code]` | Termine le shell. Sans argument, reprend le dernier code de sortie. |
| `path` | Affiche le répertoire courant. |
| `say [-n] [texte…]` | Affiche ses arguments. L’option `-n` retire le saut de ligne final. |
| `info` | Affiche l’aide intégrée. |
| `past` | Affiche l’historique de la session interactive. Les flèches haut et bas permettent de le parcourir. |
| `osinfo` | Affiche « Systèmes d’Exploitation –- UIR/ESIN ». |
| `export NOM[=valeur]` | Rend une variable accessible aux commandes externes. Sans argument, affiche l’environnement. |

Les alias `list`, `show`, `copy`, `move`, `del`, `newdir` et `newfile` lancent respectivement `ls`, `cat`, `cp`, `mv`, `rm`, `mkdir` et `touch`. Les arguments sont transmis au programme cible. Les autres commandes externes sont recherchées dans `PATH` par `execvp()`.

## Syntaxe

- `cmd > f` écrase le fichier de sortie, `cmd >> f` y ajoute la sortie et `cmd < f` prend son entrée dans le fichier.
- `cmd1 -> cmd2` transmet la sortie standard de la première commande à l’entrée standard de la seconde. Plusieurs pipes peuvent s’enchaîner.
- `cmd &` lance la commande en arrière-plan. `$!` donne le PID de la dernière commande du pipeline lancé en arrière-plan. `$?` contient le dernier statut, qui est celui de la dernière commande pour un pipeline au premier plan.
- `NOM=valeur` définit une variable. Une variable locale devient visible aux programmes externes après `export NOM`. Utilisez `$NOM` ou `${NOM}` pour insérer sa valeur.
- `$(commande)` et les accents graves exécutent une commande dans un processus enfant et insèrent sa sortie sans les sauts de ligne finaux.
- Les guillemets simples gardent le texte littéral. Les guillemets doubles préservent les espaces et autorisent les expansions. Un antislash peut protéger un caractère spécial. Un `#` au début d’un mot non cité introduit un commentaire.
- `Ctrl+C` annule la saisie au prompt ou interrompt une commande au premier plan. Après cette interruption, le statut est `130`.
- Au démarrage interactif, le shell exécute `~/.ocshrc` s’il existe. `Tab` complète les commandes, les alias ou les chemins selon la position de saisie.

Les scripts acceptent `if commande; then …; else …; fi`, `for nom in valeurs; do …; done` et `while commande; do …; done`. `else` est facultatif. Un saut de ligne peut remplacer un point-virgule. Les conditions utilisent le code de sortie d’une commande comme `test`. Les blocs peuvent être imbriqués.

Le périmètre vise la syntaxe du sujet. Une expansion reste dans son argument, y compris sans guillemets. Les jokers, les expansions arithmétiques, les affectations préfixant une commande et les opérateurs logiques de Bash ne sont pas pris en charge. Les blocs multilignes se lancent à partir d’un fichier `.ocsh`. L’historique est conservé en mémoire pendant la session.

## Démo

Lancez le shell depuis `code/`, puis essayez les commandes suivantes. Le premier `go ..` vous ramène à la racine du projet.

```text
list
go ..
path
say hello > f.txt
show f.txt
show f.txt -> wc -l
sleep 10 &
ps
osinfo
past
del f.txt
quit
```

Ensuite, lancez `./code/ocsh code/exemple.ocsh` pour montrer les trois structures de contrôle. Pour démontrer les signaux, lancez `sleep 10`, appuyez sur `Ctrl+C`, puis tapez `say $?`.

## Organisation du code

| Fichier | Responsabilité |
|---|---|
| `main.c` | Point d’entrée, prompt, chargement des fichiers |
| `terminal.c` | Saisie, historique et complétion |
| `builtins.c` | Commandes intégrées, alias et variables |
| `parse.c` | Tokenisation, guillemets et expansions |
| `execute.c` | Processus, redirections, pipes et signaux |
| `script.c` | Analyse et exécution des structures de contrôle |
