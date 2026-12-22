import { createApp } from 'vue';
// La charte et la mise en page communes aux interfaces ISNO (isno-ui, ui/shared), puis ce qui est propre au projet.
import '#isno-ui/styles/tokens.css';
import '#isno-ui/styles/base.css';
import './styles/bands.css';
import { startI18n } from './i18n/index';
import App from './App.vue';

startI18n();
createApp(App).mount('#app');
