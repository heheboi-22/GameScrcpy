import QtQuick
import QtTest

Item {
    id: root

    width: 640
    height: 480

    TestCase {
        id: testCase

        property var hintLayer: null

        name: "INP-012"
        when: windowShown

        function init() {
            failOnWarning(/.?/)
            const component = Qt.createComponent(Qt.resolvedUrl("../../../src/app/qml/KeyHintLayer.qml"))
            compare(component.status, Component.Ready, component.errorString())
            testCase.hintLayer = component.createObject(root, { width: root.width, height: root.height, shown: true,
                                                                restingOpacity: 0.3, intro: false })
            verify(testCase.hintLayer !== null)
        }

        function cleanup() {
            testCase.hintLayer.destroy()
            testCase.hintLayer = null
        }

        function test_revealedHintsAreDrawnAtFullOpacity() {
            tryCompare(testCase.hintLayer, "opacity", 0.3)
            testCase.hintLayer.revealed = true
            tryCompare(testCase.hintLayer, "opacity", 1)
            testCase.hintLayer.revealed = false
            tryCompare(testCase.hintLayer, "opacity", 0.3)
        }

        function test_revealDoesNotShowHintsThatAreHidden() {
            testCase.hintLayer.revealed = true
            tryCompare(testCase.hintLayer, "opacity", 1)
            testCase.hintLayer.shown = false
            tryCompare(testCase.hintLayer, "opacity", 0)
            verify(!testCase.hintLayer.visible)
        }

        function test_hintsScaleProportionallyWhenPictureShrinks() {
            testCase.hintLayer.picture = Qt.rect(0, 0, 1350, 900)
            testCase.hintLayer.hints = [{ control: 0, type: "tap", x: 100, y: 100, rx: 0, ry: 0, live: true,
                                          keys: [{ slot: "press", text: "F" }] },
                                        { control: 1, type: "wasd", x: 200, y: 200, rx: 60, ry: 60, live: true,
                                          keys: [{ slot: "up", text: "W" }] }]
            wait(0)
            fuzzyCompare(testCase.hintLayer.hintScale, 1, 0.001)
            const fullTap = testCase.hintLayer.frameOf(0)
            verify(fullTap.width > 0 && fullTap.height > 0)

            testCase.hintLayer.picture = Qt.rect(0, 0, 675, 450)
            wait(0)
            fuzzyCompare(testCase.hintLayer.hintScale, 0.5, 0.001)
            const halfTap = testCase.hintLayer.frameOf(0)
            fuzzyCompare(halfTap.width, fullTap.width * 0.5, 0.5)
            fuzzyCompare(halfTap.height, fullTap.height * 0.5, 0.5)

            const wasd = testCase.hintLayer.frameOf(1)
            fuzzyCompare(wasd.width, 120, 1.0)
        }
    }
}
