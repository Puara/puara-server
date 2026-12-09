// Bilingual UI strings, FR first (SAT audience).
export const strings = {
  start: { fr: 'Commencer', en: 'Start' },
  connecting: { fr: 'Connexion…', en: 'Connecting…' },
  reconnecting: { fr: 'Reconnexion…', en: 'Reconnecting…' },
  waiting: { fr: 'Le spectacle n’a pas encore commencé', en: 'The show hasn’t started yet' },
  active: { fr: 'Vous faites partie du spectacle', en: 'You are part of the show' },
  touchHint: { fr: 'Touchez l’écran', en: 'Touch the screen' },
  over: { fr: 'Merci ! Le spectacle est terminé', en: 'Thanks! The show is over' },
  zone: { fr: 'Zone', en: 'Zone' },
  tabPlay: { fr: 'Jouer', en: 'Play' },
  tabData: { fr: 'Données', en: 'Data' },
  dataHint: { fr: 'Ce que votre téléphone envoie', en: 'What your phone is sending' },
  dataOff: { fr: 'désactivé', en: 'off' },
  dataRate: { fr: 'Envois/s', en: 'Sends/s' },
  dataBattery: { fr: 'Batterie', en: 'Battery' },
  dataPaused: { fr: 'Rien n’est envoyé pour le moment', en: 'Nothing is being sent right now' },
  // a plugin surface that failed to load or crashed (surfaces/*.js)
  surfaceFailed: {
    fr: 'Cette surface n’a pas pu s’afficher',
    en: 'This surface could not be shown',
  },
  dataTouchPad: {
    fr: 'Touchez la zone ci-dessous — elle envoie comme l’onglet Jouer',
    en: 'Touch the area below — it sends just like the Play tab',
  },
};

export function t(key, lang = 'fr') {
  const entry = strings[key];
  if (!entry) {
    return key;
  }
  return `${entry.fr}${lang === 'both' ? ` / ${entry.en}` : ''}`;
}

// bilingual label "FR / EN"
export function tt(key) {
  const entry = strings[key];
  return entry ? `${entry.fr} / ${entry.en}` : key;
}

// The soundworks start screens (platform-init, checkin and their errors).
// soundworks shows them in the browser's language, French or English, so
// player.js copies these into its French table to give every phone both
// languages, like the screens above. `secure` and `askPermission` come from
// the page: an http page can never reach the motion sensors, and a browser
// with DeviceMotionEvent.requestPermission (iOS, recent Chrome) may ask for
// them right after the tap.
export function launchTexts({ secure, askPermission }) {
  const both = (fr, en) => `${fr} / ${en}`;
  return {
    common: {
      sorry: both('Désolé,', 'Sorry,'),
      defaultInited: both('Initialisation', 'Initializing:'),
      defaultErrored: both('Erreur à l’initialisation', 'Error while initializing:'),
    },
    PluginPlatformInit: {
      initializing: both('Initialisation…', 'Initializing…'),
      click: askPermission
        ? both(
            'Touchez pour commencer, puis autorisez l’accès au mouvement si on vous le demande',
            'Tap to start, then allow motion access if asked',
          )
        : both('Touchez pour commencer', 'Tap to start'),
      activating: both('Activation…', 'Activating…'),
      finalizing: both('Finalisation…', 'Finalizing…'),
      checkError: both('Cet appareil ne peut pas se joindre au spectacle', 'This device cannot join the show'),
      activateError: secure
        ? both(
            'L’accès au mouvement est refusé ou indisponible. Demandez de l’aide à l’équipe sur place',
            'Motion access was refused or is not available. Please ask a staff member',
          )
        : both(
            'Les capteurs de mouvement exigent une adresse https. Demandez de l’aide à l’équipe sur place',
            'Motion sensors need an https address. Please ask a staff member',
          ),
    },
    PluginCheckin: {
      inited: both(strings.connecting.fr, strings.connecting.en),
      errored: both('Il n’y a plus de place pour le moment, réessayez plus tard', 'No place left right now, try again later'),
    },
  };
}
