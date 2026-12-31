/*
 * SPDX-License-Identifier: GPL-3.0-only
 * MuseScore-CLA-applies
 *
 * MuseScore
 * Music Composition & Notation
 *
 * Copyright (C) 2021 MuseScore BVBA and others
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */
import QtQuick

import Muse.Ui
import Muse.UiComponents
import Audacity.AppShell
import Audacity.UiComponents 1.0
import Audacity.Preferences

PreferencesPage {
    id: root

    Component.onCompleted: {
        preferencesModel.load()
    }

    GeneralPreferencesModel {
        id: preferencesModel
    }

    Column {
        width: parent.width
        spacing: root.sectionsSpacing

        LanguagesSection {
            id: languagesSection

            languages: preferencesModel.languages
            currentLanguageCode: preferencesModel.currentLanguageCode
            isNeedRestart: preferencesModel.restartRequired

            navigation.section: root.navigationSection
            navigation.order: root.navigationOrderStart + 1

            onLanguageSelected: function (languageCode) {
                preferencesModel.currentLanguageCode = languageCode
            }

            onFocusChanged: {
                if (activeFocus) {
                    root.ensureContentVisibleRequested(Qt.rect(x, y, width, height))
                }
            }
        }

        BaseSection {
            id: controlSection
            objectName: "audioControlSection"
            visible: preferencesModel.audioControlActive !== -4
            readonly property string language: preferencesModel.currentLanguageCode.toLowerCase()
            readonly property bool es: language.startsWith("es") ||
                                       ((language === "" || language.startsWith("system")) && Qt.locale().name.startsWith("es"))
            readonly property int activeMode: preferencesModel.audioControlActive
            readonly property var labels: es ? ["Desactivado", "Solo lectura", "Transporte", "Edición y archivos", "Edición y PCM"]
                                             : ["Off", "Read only", "Transport", "Editing and files", "Editing and PCM"]
            title: es ? "AudioControl · IA y comandos" : "AudioControl · AI and commands"
            navigation.section: root.navigationSection
            navigation.order: root.navigationOrderStart + 2
            onFocusChanged: {
                if (activeFocus) {
                    root.ensureContentVisibleRequested(Qt.rect(x, y, width, height))
                }
            }

            Row {
                spacing: 16
                StyledDropdown {
                    id: startupMode
                    objectName: "audioControlStartup"
                    width: controlSection.columnWidth
                    model: controlSection.labels
                    currentIndex: preferencesModel.audioControlStartup
                    navigation.panel: controlSection.navigation
                    navigation.column: 1
                    navigation.name: "AudioControlStartup"
                    navigation.accessible.name: (controlSection.es ? "Al abrir Audatown, " : "On startup, ") + currentText
                    onActivated: function(index, value) {
                        preferencesModel.audioControlStartup = index
                    }
                }
                StyledTextLabel {
                    anchors.verticalCenter: parent.verticalCenter
                    text: {
                        const mode = controlSection.activeMode
                        const es = controlSection.es
                        if (mode === -3)
                            return es ? "El proyecto ha cambiado" : "The project changed"
                        if (mode === -2)
                            return es ? "Sesión local ocupada" : "Local session busy"
                        if (mode < 0)
                            return es ? "Puente no disponible" : "Bridge unavailable"
                        return (es ? "Ahora · " : "Now · ") + controlSection.labels[mode]
                    }
                }
            }
            StyledTextLabel {
                width: parent.width
                horizontalAlignment: Text.AlignLeft
                wrapMode: Text.WordWrap
                maximumLineCount: 6
                text: {
                    const es = controlSection.es
                    const notes = es ? [
                        "El editor se abrirá sin el puente de control.",
                        "Las aplicaciones locales podrán consultar pistas, clips y reloj.",
                        "Permite consultar el proyecto, reproducir, seleccionar y crear bucles.",
                        "Permite vínculos, color, M/S, divisiones, transferencias CAF, guardar proyectos y renombrar clips con confirmación.",
                        "Incluye edición y archivos. También permite a los clientes leer audio y aplicar cambios por lotes sin diálogo de confirmación."
                    ] : [
                        "The editor will start without the control bridge.",
                        "Local clients can read tracks, clips and the project clock.",
                        "Allows project queries, playback, selections and loops.",
                        "Allows track links, colors, mute, solo, splits, CAF transfers, project saves and confirmed clip renames.",
                        "Includes editing and files. Also allows clients to read audio and apply batch edits without a confirmation dialog."
                    ]
                    return notes[preferencesModel.audioControlStartup] +
                           (es ? " Se aplica al reiniciar Audatown para todos los clientes locales."
                               : " Applies to all local clients after restarting Audatown.")
                }
            }
        }

        NumberFormatSection {
            id: numberFormatSection

            numberFormats: ["System (English)"] //! TODO AU4: implement formats model
            currentNumberFormatCode: "System (English)"

            navigation.section: root.navigationSection
            navigation.order: root.navigationOrderStart + 3

            onNumberFormatSelected: function (numberFormatCode) {
                preferencesModel.setNumberFormat(numberFormatCode)
            }

            onFocusChanged: {
                if (activeFocus) {
                    root.ensureContentVisibleRequested(Qt.rect(x, y, width, height))
                }
            }
        }

        SeparatorLine {}

        TemporaryFilesSection {
            id: temporaryFilesSection

            navigation.section: root.navigationSection
            navigation.order: root.navigationOrderStart + 4

            temporaryPath: preferencesModel.temporaryDir

            onTemporaryFilesLocationChanged: function (path) {
                preferencesModel.setTemporaryDir(path)
            }

            onFocusChanged: {
                if (activeFocus) {
                    root.ensureContentVisibleRequested(Qt.rect(x, y, width, height))
                }
            }
        }

        FreeSpaceSection {
            id: freeSpaceSection

            availableSpace: preferencesModel.availableSpace
        }

        SeparatorLine {}

        FFmpegLibrarySection {
            id: ffmpegLibrarySection

            navigation.section: root.navigationSection
            navigation.order: root.navigationOrderStart + 5

            onFocusChanged: {
                if (activeFocus) {
                    root.ensureContentVisibleRequested(Qt.rect(x, y, width, height))
                }
            }
        }
    }
}
